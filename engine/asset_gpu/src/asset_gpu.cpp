#include "aether/asset_gpu/asset_gpu.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <format>
#include <iterator>
#include <map>
#include <set>
#include <tuple>

#include "aether/assets/pixels.h"
#include "aether/assets/texture.h"

#define AETHER_GPU_TRY(name, expression)                              \
    auto name##_result = (expression);                                \
    if (!name##_result) return std::unexpected(name##_result.error()); \
    auto name = std::move(*name##_result)

namespace aether::asset_gpu {
namespace {

using assets::AssetHandle;
using rhi::Use;

constexpr Use kBufferReads = Use::vertex_input | Use::vertex_read | Use::fragment_read | Use::compute_read | Use::accel_input;

struct MeshResource {
    std::shared_ptr<const assets::Model> source;  // whose mesh `index` this is
    std::size_t index = 0;
    rhi::Owned<rhi::BufferHandle> positions, attributes, indices;
    Mesh view;
    RayMesh ray;
    std::uint64_t bytes = 0;
};

struct TextureResource;
using TextureIndex = std::map<std::pair<std::string, assets::TextureFormat>, std::weak_ptr<TextureResource>>;

struct TextureResource {
    // Once published, remove just this key when the last model lets go.
    // The map iterator survives unrelated insertions and retirements.
    TextureIndex* index = nullptr;
    TextureIndex::iterator slot{};
    ~TextureResource() {
        if (index) index->erase(slot);
    }

    assets::TextureFormat format{};
    rhi::Owned<rhi::TextureHandle> texture;
    Texture view;
    std::uint64_t bytes = 0;
    std::vector<std::string> problems;
    float mean_luminance = 1;
    // One for all the models that use it, so ray tracing knows it once.
    std::uint64_t rt_id = 0;
    assets::MipChain levels;  // what is still to be copied
    bool uploaded = false;
};

rhi::AddressMode address_of(assets::Wrap wrap) {
    return wrap == assets::Wrap::clamp ? rhi::AddressMode::clamp : wrap == assets::Wrap::mirror ? rhi::AddressMode::mirror : rhi::AddressMode::repeat;
}

// One version of one model on the GPU. Meshes may be shared with the version before, textures with any model.
struct Version {
    std::shared_ptr<const assets::Model> source;
    std::vector<std::shared_ptr<MeshResource>> meshes;
    std::vector<std::shared_ptr<TextureResource>> textures;
    rhi::Owned<rhi::BufferHandle> materials;
    std::vector<radiance::RtMaterial> rt_materials;
    Model view;
    std::vector<std::string> problems;  // of its materials
    std::uint64_t new_bytes = 0;  // of its meshes and materials, what the version before does not have
    std::uint64_t texture_bytes = 0;  // of view.bytes: textures, which are counted once however many use them
    // The texel bytes that the steps point into, where `source` does not hold them.
    std::shared_ptr<const std::vector<assets::TextureData>> texels;
};

// Something still to be copied. Buffer steps may be split; texture steps are one mip.
struct Step {
    rhi::BufferHandle buffer;
    std::uint64_t offset = 0;
    std::shared_ptr<const std::vector<std::byte>> owned;  // made for this upload
    std::span<const std::byte> bytes;
    std::weak_ptr<TextureResource> texture;  // nobody has to wait for a texture that no model holds any more
    bool to_texture = false;
    std::uint32_t mip = 0;
    const assets::Mip* level = nullptr;  // the source of `bytes`
    bool decode = false;  // BC blocks to RGBA8 as they go
};

struct Entry {
    std::unique_ptr<Version> resident, loading;
    std::deque<Step> steps;  // of `loading`
    std::uint64_t wanted_at = 0;
    const assets::Model* failed = nullptr;  // could not be made; not tried again
    std::string problem;                    // why the wanted content is not on its way
    std::shared_ptr<assets::Pixels> reading;  // asked for and not here yet
    std::uint64_t reading_bytes = 0;
};

// Models whose bytes may be read or held for upload at once, so that many of them neither move
// memory all at once nor all sit in it.
constexpr std::size_t kMostReads = 2;

std::uint64_t mip_bytes(const assets::TextureData& t, std::size_t level, bool decode) {
    const std::uint64_t w = t.mips[level].width, h = t.mips[level].height;
    if (t.format == assets::TextureFormat::rgba8 || decode) return w * h * 4;
    return (w + 3) / 4 * ((h + 3) / 4) * 16;
}

std::uint64_t pending_of(const std::deque<Step>& steps) {
    std::uint64_t total = 0;
    for (const Step& s : steps) {
        if (s.to_texture && s.texture.expired()) continue;
        total += s.to_texture && s.decode ? s.bytes.size() * 4 : s.bytes.size();
    }
    return total;
}

template <class T, class Allocator>
std::shared_ptr<const std::vector<std::byte>> bytes_of(const std::vector<T, Allocator>& values) {
    const auto raw = std::as_bytes(std::span(values));
    return std::make_shared<const std::vector<std::byte>>(raw.begin(), raw.end());
}

rhi::Format format_of(const assets::TextureData& t, bool decode) {
    using F = assets::TextureFormat;
    if (t.format == F::bc7 && !decode) return t.srgb ? rhi::Format::bc7_srgb : rhi::Format::bc7_unorm;
    if (t.format == F::bc5 && !decode) return rhi::Format::bc5_unorm;
    return t.srgb ? rhi::Format::rgba8_srgb : rhi::Format::rgba8_unorm;
}

float linear(float encoded) { return encoded <= 0.04045f ? encoded / 12.92f : std::pow((encoded + 0.055f) / 1.055f, 2.4f); }

// Mean luminance from the smallest mip, which is the average of all of them.
float mean_luminance(const assets::TextureData& t) {
    const auto p = assets::read_texel(t, t.mips.size() - 1, 0, 0);
    float rgb[3];
    for (std::size_t c = 0; c < 3; ++c) rgb[c] = t.srgb ? linear(p[c] / 255.0f) : p[c] / 255.0f;
    return 0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2];
}

std::array<float, 6> uv_rows(const assets::TextureRef& r) {
    // uv' = offset + rotate(rotation) * (uv * scale), KHR_texture_transform.
    const float c = std::cos(r.rotation), s = std::sin(r.rotation);
    return {c * r.scale.x, s * r.scale.y, r.offset.x, -s * r.scale.x, c * r.scale.y, r.offset.y};
}

RayMesh ray_mesh(const assets::MeshData& mesh) {
    RayMesh out;
    std::vector<std::uint32_t> remap(mesh.positions.size(), ~0u);
    for (const assets::Submesh& submesh : mesh.submeshes) {
        const assets::Lod& full = submesh.lods.front();
        out.geometries.push_back({static_cast<std::uint32_t>(out.indices.size()), full.index_count});
        for (std::uint32_t i = 0; i < full.index_count; ++i) {
            const std::uint32_t v = mesh.indices[full.index_offset + i];
            if (remap[v] == ~0u) {
                remap[v] = static_cast<std::uint32_t>(out.positions.size());
                out.positions.push_back(mesh.positions[v]);
                out.normals.push_back(v < mesh.normals.size() ? mesh.normals[v] : Vec3{0, 1, 0});
                if (!mesh.uv0.empty()) out.uvs.push_back({mesh.uv0[v].x, mesh.uv0[v].y});
                if (!mesh.colors.empty()) out.colors.push_back(mesh.colors[v]);
            }
            out.indices.push_back(remap[v]);
        }
    }
    return out;
}

assets::MeshData cube() {
    assets::MeshData m;
    m.name = "placeholder";
    for (int face = 0; face < 6; ++face) {
        const int axis = face / 2;
        const float side = face % 2 ? -0.5f : 0.5f;
        const auto first = static_cast<std::uint32_t>(m.positions.size());
        for (int corner = 0; corner < 4; ++corner) {
            float p[3]{}, n[3]{};
            const float a = corner == 1 || corner == 2 ? 0.5f : -0.5f, b = corner >= 2 ? 0.5f : -0.5f;
            p[axis] = side;
            p[(axis + 1) % 3] = a;
            p[(axis + 2) % 3] = b * (face % 2 ? -1.0f : 1.0f);
            n[axis] = side * 2;
            m.positions.push_back({p[0], p[1], p[2]});
            m.normals.push_back({n[0], n[1], n[2]});
            m.uv0.push_back({a + 0.5f, b + 0.5f});
        }
        for (const std::uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) m.indices.push_back(first + i);
    }
    assets::Submesh sub;
    sub.lods = {{.index_offset = 0, .index_count = 36}};
    m.submeshes = {sub};
    m.bounds = sub.bounds = {{-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f}};
    return m;
}

assets::Model placeholder_model() {
    assets::Model m;
    m.meshes = {cube()};
    assets::TextureData t;
    t.name = "placeholder";
    t.srgb = true;
    assets::Mip mip{4, 4, {}};
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            const std::uint8_t shade = ((x / 2) + (y / 2)) % 2 ? 90 : 160;
            mip.bytes.insert(mip.bytes.end(), {shade, shade, shade, 255});
        }
    }
    t.mips = {mip};
    t.content_hash = "placeholder";
    m.textures = {t};
    assets::MaterialData material;
    material.metallic = 0;
    material.base_color_texture.texture = 0;
    m.materials = {material};
    m.meshes[0].submeshes[0].material = 0;
    return m;
}

}  // namespace

struct AssetGpu::Impl {
    rhi::Device& device;
    Config config;
    bool bc = false;
    std::map<std::tuple<assets::Wrap, assets::Wrap, bool>, rhi::Owned<rhi::SamplerHandle>> samplers;
    std::map<std::tuple<assets::Wrap, assets::Wrap, bool>, rhi::Descriptor> sampler_descriptors;
    // Must outlive every TextureResource. Only versions in entries and
    // stand_in retain them across calls. Pending uploads use weak pointers.
    TextureIndex shared;
    std::map<AssetHandle, Entry> entries;
    std::unique_ptr<Version> stand_in;
    std::deque<Step> stand_in_steps;
    std::uint64_t frame = 0;
    std::uint64_t next_rt_version = 1;
    std::deque<Step> texture_steps;
    std::uint64_t next_texture = 1;
    // Texture assets named by the last update: model and index.
    std::map<AssetHandle, std::pair<AssetHandle, std::uint32_t>> named;
    Stats stats;

    // Adds to stats.problems, which every update() gathers afresh from what it was asked for.
    void report(const std::string& text) {
        if (!text.empty() && stats.problems.size() < 20 && std::ranges::find(stats.problems, text) == stats.problems.end()) {
            stats.problems.push_back(text);
        }
    }

    Result<rhi::Descriptor> sampler(assets::Wrap u, assets::Wrap v, bool nearest) {
        const auto key = std::tuple{u, v, nearest};
        if (const auto it = sampler_descriptors.find(key); it != sampler_descriptors.end()) return it->second;
        const auto filter = nearest ? rhi::Filter::nearest : rhi::Filter::linear;
        AETHER_GPU_TRY(made, device.create_sampler({.min_mag = filter, .mip = rhi::Filter::linear, .address = {address_of(u), address_of(v)},
                                                    .max_anisotropy = nearest ? 1u : 8u, .label = "asset"}));
        AETHER_GPU_TRY(descriptor, device.sampler_descriptor(made.get()));
        samplers.emplace(key, std::move(made));
        sampler_descriptors.emplace(key, descriptor);
        return descriptor;
    }

    Result<rhi::Owned<rhi::BufferHandle>> buffer(std::uint64_t size, rhi::MemoryCategory category, std::string label) {
        return device.create_buffer({.size = std::max<std::uint64_t>(size, 16), .category = category, .label = std::move(label)});
    }

    static std::uint64_t mesh_bytes(const assets::MeshData& m) {
        return m.positions.size() * (kPositionStride + kAttributeStride) + m.indices.size() * 4;
    }
    std::uint64_t texture_bytes(const assets::TextureData& t) const {
        std::uint64_t total = 0;
        const bool decode = t.format != assets::TextureFormat::rgba8 && !bc;
        for (std::size_t i = 0; i < t.mips.size(); ++i) total += mip_bytes(t, i, decode);
        return total;
    }

    Result<std::shared_ptr<MeshResource>> make_mesh(std::shared_ptr<const assets::Model> model, std::size_t index,
                                                    std::uint64_t rt_id, std::deque<Step>& steps) {
        const assets::MeshData& m = model->meshes[index];
        auto out = std::make_shared<MeshResource>();
        out->source = model;
        out->index = index;
        out->bytes = mesh_bytes(m);
        const std::size_t n = m.positions.size();
        std::vector<float> attributes(n * 9);
        for (std::size_t i = 0; i < n; ++i) {
            const Vec3 normal = i < m.normals.size() ? m.normals[i] : Vec3{0, 1, 0};
            const assets::Vec2 uv = i < m.uv0.size() ? m.uv0[i] : assets::Vec2{};
            const assets::Float4 t = i < m.tangents.size() ? m.tangents[i] : assets::Float4{1, 0, 0, 1};
            const float values[9] = {normal.x, normal.y, normal.z, uv.x, uv.y, t[0], t[1], t[2], t[3]};
            std::memcpy(&attributes[i * 9], values, sizeof(values));
        }
        AETHER_GPU_TRY(positions, buffer(n * kPositionStride, rhi::MemoryCategory::geometry, m.name + " positions"));
        AETHER_GPU_TRY(attribute_buffer, buffer(n * kAttributeStride, rhi::MemoryCategory::geometry, m.name + " attributes"));
        AETHER_GPU_TRY(indices, buffer(m.indices.size() * 4, rhi::MemoryCategory::geometry, m.name + " indices"));
        AETHER_GPU_TRY(positions_descriptor, device.buffer_descriptor(positions.get()));
        AETHER_GPU_TRY(attributes_descriptor, device.buffer_descriptor(attribute_buffer.get()));
        AETHER_GPU_TRY(indices_descriptor, device.buffer_descriptor(indices.get()));

        const auto copy = [&](rhi::BufferHandle to, std::shared_ptr<const std::vector<std::byte>> data) {
            if (!data->empty()) steps.push_back({.buffer = to, .owned = data, .bytes = *data});
        };
        copy(positions.get(), bytes_of(m.positions));
        copy(attribute_buffer.get(), bytes_of(attributes));
        copy(indices.get(), bytes_of(m.indices));

        Mesh& view = out->view;
        view.name = m.name;
        view.positions = positions.get();
        view.attributes = attribute_buffer.get();
        view.indices = indices.get();
        view.positions_descriptor = positions_descriptor;
        view.attributes_descriptor = attributes_descriptor;
        view.indices_descriptor = indices_descriptor;
        view.vertex_count = static_cast<std::uint32_t>(n);
        view.index_count = static_cast<std::uint32_t>(m.indices.size());
        view.bounds = m.bounds;
        const auto material_count = static_cast<std::uint32_t>(model->materials.size());
        for (const assets::Submesh& submesh : m.submeshes) {
            Submesh s;
            for (const assets::Lod& lod : submesh.lods) s.lods.push_back({lod.index_offset, lod.index_count});
            s.material = submesh.material >= 0 && static_cast<std::uint32_t>(submesh.material) < material_count
                             ? static_cast<std::uint32_t>(submesh.material)
                             : material_count;
            view.submeshes.push_back(std::move(s));
        }
        view.rt_id = rt_id;
        view.rt_version = next_rt_version++;
        out->ray = ray_mesh(m);
        out->positions = std::move(positions);
        out->attributes = std::move(attribute_buffer);
        out->indices = std::move(indices);
        return out;
    }

    std::shared_ptr<TextureResource> find_texture(const assets::TextureData& t) const {
        const auto it = shared.find({t.content_hash, t.format});
        return it == shared.end() ? nullptr : it->second.lock();
    }

    // The one there is of this content, or a new one with its copies queued.
    Result<std::shared_ptr<TextureResource>> make_texture(const assets::TextureData& t) {
        if (auto there = find_texture(t)) return there;
        auto out = std::make_shared<TextureResource>();
        const bool decode = t.format != assets::TextureFormat::rgba8 && !bc;
        const rhi::Format format = format_of(t, decode);
        AETHER_GPU_TRY(texture, device.create_texture({.format = format, .width = t.mips[0].width, .height = t.mips[0].height,
                                                       .mips = static_cast<std::uint32_t>(t.mips.size()), .label = t.name}));
        AETHER_GPU_TRY(descriptor, device.texture_descriptor(texture.get()));
        AETHER_GPU_TRY(sample, sampler(t.wrap_u, t.wrap_v, t.nearest));
        out->format = t.format;
        out->bytes = texture_bytes(t);
        out->mean_luminance = mean_luminance(t);
        out->view = {.handle = texture.get(), .descriptor = descriptor, .sampler = sample, .format = format,
                     .width = t.mips[0].width, .height = t.mips[0].height, .mips = static_cast<std::uint32_t>(t.mips.size()), .address = {address_of(t.wrap_u), address_of(t.wrap_v)}};
        out->texture = std::move(texture);
        out->rt_id = kRtIdBase | next_texture++ << 24 | 0x800000u;
        out->levels = t.mips;
        if (decode) ++stats.decoded_textures;
        const assets::MipChain& levels = out->levels;
        for (std::uint32_t mip = 0; mip < levels.size(); ++mip) {
            texture_steps.push_back({.bytes = std::as_bytes(std::span(levels[mip].bytes)), .texture = out, .to_texture = true,
                                     .mip = mip, .level = &levels[mip], .decode = decode});
        }
        out->slot = shared.insert_or_assign({t.content_hash, t.format}, out).first;
        out->index = &shared;
        return out;
    }

    Result<void> make_materials(Version& v, std::uint64_t key, std::deque<Step>& steps) {
        const assets::Model& model = *v.source;
        std::vector<assets::MaterialData> materials = model.materials;
        materials.emplace_back();  // glTF's default material
        std::vector<GpuMaterial> records(materials.size());
        for (std::size_t i = 0; i < materials.size(); ++i) {
            const assets::MaterialData& m = materials[i];
            GpuMaterial& g = records[i];
            const Vec3 nits{m.emissive_color.x * m.emissive_nits, m.emissive_color.y * m.emissive_nits, m.emissive_color.z * m.emissive_nits};
            const float cutoff = m.alpha_mode == scene::AlphaMode::mask ? m.alpha_cutoff : -1.0f;
            g.base_color = {m.base_color.x, m.base_color.y, m.base_color.z, m.opacity};
            g.emissive = {nits.x, nits.y, nits.z, cutoff};
            g.metallic = m.metallic;
            g.roughness = m.roughness;
            g.normal_scale = m.normal_scale;
            g.occlusion_strength = m.occlusion_strength;
            g.uv_transform = uv_rows(m.base_color_texture);
            g.flags = (m.double_sided ? std::uint32_t{kDoubleSided} : 0u) | (m.unlit ? std::uint32_t{kUnlit} : 0u) |
                      (m.alpha_mode == scene::AlphaMode::mask ? std::uint32_t{kMasked} : 0u) |
                      (m.alpha_mode == scene::AlphaMode::blend ? std::uint32_t{kBlended} : 0u);

            const auto bind = [&](const assets::TextureRef& ref, MaterialFlag flag, rhi::Descriptor& texture,
                                  rhi::Descriptor& sample) -> std::uint64_t {
                if (ref.texture < 0 || static_cast<std::size_t>(ref.texture) >= v.textures.size()) return 0;
                const Texture& t = v.textures[static_cast<std::size_t>(ref.texture)]->view;
                texture = t.descriptor;
                sample = t.sampler;
                g.flags |= flag;
                if (ref.uv_set != 0) v.problems.push_back("material '" + m.name + "' uses a second UV set, which is not uploaded");
                if (uv_rows(ref) != g.uv_transform) v.problems.push_back("material '" + m.name + "' transforms its textures differently; the base colour's is used");
                return v.textures[static_cast<std::size_t>(ref.texture)]->rt_id;
            };
            radiance::RtMaterial rt{.id = kRtIdBase | key << 24 | (i + 1), .base_color = m.base_color, .opacity = m.opacity, .emissive = nits,
                                    .roughness = m.roughness, .metallic = m.metallic, .alpha_cutoff = cutoff};
            rt.base_color_texture = bind(m.base_color_texture, kBaseColorTexture, g.base_color_texture, g.base_color_sampler);
            rt.surface_texture = bind(m.metallic_roughness_texture, kMetallicRoughnessTexture, g.metallic_roughness_texture,
                                      g.metallic_roughness_sampler);
            (void)bind(m.normal_texture, kNormalTexture, g.normal_texture, g.normal_sampler);
            rt.emissive_texture = bind(m.emissive_texture, kEmissiveTexture, g.emissive_texture, g.emissive_sampler);
            (void)bind(m.occlusion_texture, kOcclusionTexture, g.occlusion_texture, g.occlusion_sampler);
            if (rt.emissive_texture) rt.emissive_texture_mean = v.textures[static_cast<std::size_t>(m.emissive_texture.texture)]->mean_luminance;
            rt.uv_transform = g.uv_transform;
            v.rt_materials.push_back(rt);
        }
        AETHER_GPU_TRY(made, buffer(records.size() * sizeof(GpuMaterial), rhi::MemoryCategory::geometry, "asset materials"));
        AETHER_GPU_TRY(descriptor, device.buffer_descriptor(made.get()));
        v.view.materials = made.get();
        v.view.materials_descriptor = descriptor;
        v.view.material_count = static_cast<std::uint32_t>(records.size());
        const auto data = bytes_of(records);
        steps.push_back({.buffer = made.get(), .owned = data, .bytes = *data});
        v.materials = std::move(made);
        return {};
    }

    // Meshes and textures that the old version already has in the same form are taken over.
    static std::shared_ptr<MeshResource> kept_mesh(const Version* old, const assets::MeshData& m) {
        if (!old) return nullptr;
        for (const auto& r : old->meshes) {
            if (r->source->meshes[r->index] == m) return r;
        }
        return nullptr;
    }
    std::uint64_t bytes_needed(const assets::Model& model, const Version* old) const {
        std::uint64_t total = 0;
        if (config.geometry) {
            total = (model.materials.size() + 1) * sizeof(GpuMaterial);
            for (const assets::MeshData& m : model.meshes) total += kept_mesh(old, m) ? 0 : mesh_bytes(m);
        }
        std::set<std::pair<std::string_view, assets::TextureFormat>> counted;
        for (const assets::TextureData& t : model.textures) {
            if (counted.emplace(t.content_hash, t.format).second && !find_texture(t)) total += texture_bytes(t);
        }
        return total;
    }

    // `texels`: the textures with their bytes; null if `source` holds them or they are all on the GPU already.
    Result<std::unique_ptr<Version>> make_version(std::shared_ptr<const assets::Model> source, std::uint64_t key,
                                                  const Version* old, std::deque<Step>& steps,
                                                  std::shared_ptr<const std::vector<assets::TextureData>> texels = {}) {
        auto v = std::make_unique<Version>();
        v->source = source;
        v->texels = std::move(texels);
        for (std::size_t i = 0; i < source->textures.size(); ++i) {
            const assets::TextureData& t = v->texels ? (*v->texels)[i] : source->textures[i];
            AETHER_GPU_TRY(resource, make_texture(t));
            v->view.bytes += resource->bytes;
            v->texture_bytes += resource->bytes;
            v->view.textures.push_back(resource->view);
            v->view.textures.back().rt_id = resource->rt_id;
            v->view.textures.back().rt_version = std::uint64_t{resource->view.handle.generation} << 32 | resource->view.handle.index;
            v->textures.push_back(std::move(resource));
        }
        for (std::size_t i = 0; config.geometry && i < source->meshes.size(); ++i) {
            auto resource = kept_mesh(old, source->meshes[i]);
            if (resource) {
                // The same data: point at the new model, so that the old one can be freed.
                resource->source = source;
                resource->index = i;
            } else {
                AETHER_GPU_TRY(made, make_mesh(source, i, kRtIdBase | key << 24 | (i + 1), steps));
                v->new_bytes += made->bytes;
                resource = std::move(made);
            }
            v->view.bytes += resource->bytes;
            v->meshes.push_back(std::move(resource));
        }
        if (!config.geometry) {
            v->view.placeholder = false;
            return v;
        }
        if (auto ok = make_materials(*v, key, steps); !ok) return std::unexpected(std::move(ok.error()));
        v->new_bytes += v->view.material_count * sizeof(GpuMaterial);
        v->view.bytes += v->view.material_count * sizeof(GpuMaterial);
        for (const auto& resource : v->meshes) {
            Mesh mesh = resource->view;
            mesh.ray = &resource->ray;
            for (const Submesh& s : mesh.submeshes) mesh.rt_materials.push_back(v->rt_materials[s.material].id);
            v->view.meshes.push_back(std::move(mesh));
        }
        v->view.placeholder = false;
        return v;
    }

    // Records steps until `allowance` is spent. The first step of a frame may exceed it.
    void upload(std::deque<Step>& steps, rhi::CommandList& commands, std::uint64_t allowance, bool& wrote_buffers) {
        while (!steps.empty()) {
            Step& step = steps.front();
            if (step.to_texture) {
                const auto resource = step.texture.lock();
                if (!resource) {
                    steps.pop_front();
                    continue;
                }
                const std::uint64_t size = step.decode ? step.bytes.size() * 4 : step.bytes.size();
                if (stats.uploaded_bytes != 0 && stats.uploaded_bytes + size > allowance) return;
                const rhi::TextureHandle texture = resource->view.handle;
                commands.barrier(texture, Use::none, Use::copy_write, step.mip, 1);
                if (step.decode) {
                    const assets::Mip& mip = *step.level;
                    std::vector<std::byte> decoded(std::size_t{mip.width} * mip.height * 4);
                    assets::TextureData one;
                    one.format = resource->format;
                    one.mips = {mip};
                    for (std::uint32_t y = 0; y < mip.height; ++y) {
                        for (std::uint32_t x = 0; x < mip.width; ++x) {
                            const auto texel = assets::read_texel(one, 0, x, y);
                            std::memcpy(&decoded[(std::size_t{y} * mip.width + x) * 4], texel.data(), 4);
                        }
                    }
                    commands.upload_texture(texture, step.mip, 0, decoded);
                } else {
                    commands.upload_texture(texture, step.mip, 0, step.bytes);
                }
                commands.barrier(texture, Use::copy_write, kTextureUses, step.mip, 1);
                stats.uploaded_bytes += size;
                if (step.mip + 1 == resource->view.mips) {
                    resource->uploaded = true;
                    resource->levels.clear();
                }
            } else {
                const std::uint64_t room = allowance > stats.uploaded_bytes ? allowance - stats.uploaded_bytes : 0;
                const std::size_t size = static_cast<std::size_t>(std::min<std::uint64_t>(step.bytes.size(), room & ~std::uint64_t{3}));
                if (size == 0) return;
                commands.update_buffer(step.buffer, step.offset, step.bytes.first(size));
                wrote_buffers = true;
                stats.uploaded_bytes += size;
                if (size < step.bytes.size()) {
                    step.bytes = step.bytes.subspan(size);
                    step.offset += size;
                    return;
                }
            }
            steps.pop_front();
        }
    }

    // Meshes and materials per model, each texture once. `only_wanted`: of what this frame asks for.
    std::uint64_t held_bytes(bool only_wanted = false) const {
        std::uint64_t total = 0;
        std::set<const TextureResource*> seen;
        const auto textures = [&](const Version& v) {
            for (const auto& t : v.textures) total += seen.insert(t.get()).second ? t->bytes : 0;
        };
        if (stand_in) total += stand_in->view.bytes - stand_in->texture_bytes, textures(*stand_in);
        for (const auto& [handle, entry] : entries) {
            if (only_wanted && entry.wanted_at != frame) continue;
            if (entry.resident) total += entry.resident->view.bytes - entry.resident->texture_bytes, textures(*entry.resident);
            if (entry.loading) total += entry.loading->new_bytes, textures(*entry.loading);
        }
        return total;
    }

    // Drops resident models nobody wants this frame, oldest first, until `extra` more bytes fit.
    bool make_room(std::uint64_t extra) {
        if (held_bytes() + extra <= config.max_bytes) return true;
        if (held_bytes(true) + extra > config.max_bytes) return false;  // evicting would not help
        while (held_bytes() + extra > config.max_bytes) {
            auto oldest = entries.end();
            for (auto it = entries.begin(); it != entries.end(); ++it) {
                if (it->second.wanted_at == frame || (!it->second.resident && !it->second.loading)) continue;
                if (oldest == entries.end() || it->second.wanted_at < oldest->second.wanted_at) oldest = it;
            }
            if (oldest == entries.end()) return false;
            entries.erase(oldest);
        }
        return true;
    }
};

AssetGpu::AssetGpu(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
AssetGpu::~AssetGpu() = default;

Result<std::unique_ptr<AssetGpu>> AssetGpu::create(rhi::Device& device, const Config& config) {
    auto impl = std::make_unique<Impl>(Impl{.device = device, .config = config});
    impl->config.upload_bytes_per_frame = std::max<std::uint64_t>(config.upload_bytes_per_frame, 64 << 10);
    impl->bc = device.has(rhi::Capability::bc_textures);
    auto made = impl->make_version(std::make_shared<const assets::Model>(placeholder_model()), 0, nullptr, impl->stand_in_steps);
    if (!made) return std::unexpected(std::move(made.error()));
    impl->stand_in = std::move(*made);
    // The stand-in goes ahead of everything, its texture included.
    std::ranges::move(impl->texture_steps, std::back_inserter(impl->stand_in_steps));
    impl->texture_steps.clear();
    impl->stand_in->view.placeholder = true;
    return std::unique_ptr<AssetGpu>(new AssetGpu(std::move(impl)));
}

std::vector<Wanted> resolve(const assets::AssetDatabase& database, std::span<const AssetHandle> handles) {
    std::map<AssetHandle, Wanted> models;
    for (const AssetHandle handle : handles) {
        const auto info = database.info(handle);
        if (!info) {
            models[handle].model = handle;  // gone
            continue;
        }
        const auto owner = database.find(info->source);
        if (!owner) continue;
        Wanted& wanted = models[*owner];
        wanted.model = *owner;
        wanted.content = database.model(*owner);
        const auto index = database.index_of(handle);
        if (info->type == assets::AssetType::texture && index) wanted.textures.emplace_back(handle, *index);
    }
    std::vector<Wanted> out;
    out.reserve(models.size());
    for (auto& [handle, wanted] : models) out.push_back(std::move(wanted));
    return out;
}

Result<void> AssetGpu::update(rhi::CommandList& commands, std::span<const Wanted> wanted) {
    Impl& s = *impl_;
    ++s.frame;
    s.stats.uploaded_bytes = 0;
    s.stats.over_budget = 0;
    s.stats.reading = 0;
    bool wrote_buffers = false;
    // Tiny, and everything else falls back on it, so it goes outside the allowance.
    s.upload(s.stand_in_steps, commands, ~std::uint64_t{0}, wrote_buffers);
    s.stats.uploaded_bytes = 0;

    s.named.clear();
    for (const Wanted& w : wanted) {
        if (!w.content) {
            s.entries.erase(w.model);
            continue;
        }
        s.entries[w.model].wanted_at = s.frame;
        for (const auto& [texture, index] : w.textures) s.named[texture] = {w.model, index};
    }
    // A read nobody waits for any more must not keep its place among the few.
    for (auto& [handle, entry] : s.entries) {
        if (entry.wanted_at != s.frame) entry.reading.reset();
    }

    for (const Wanted& w : wanted) {
        if (!w.content) continue;
        Entry& entry = s.entries[w.model];
        const std::shared_ptr<const assets::Model>& source = w.content;
        const auto name = [&] { return std::format("model {}", w.model.value); };
        if (entry.resident && entry.resident->source == source) {
            entry.problem.clear();
            continue;
        }
        if (entry.loading && entry.loading->source == source) continue;
        if (entry.failed == source.get()) continue;
        entry.loading.reset();  // overtaken
        entry.steps.clear();
        entry.reading.reset();
        const std::uint64_t need = s.bytes_needed(*source, entry.resident.get());
        if (!s.make_room(need)) {
            ++s.stats.over_budget;
            const std::string what = source->meshes.empty() ? name() : source->meshes.front().name;
            entry.problem = std::format("{} needs {} bytes, which the budget does not allow", what, need);
            continue;
        }
        entry.problem.clear();
        std::shared_ptr<const std::vector<assets::TextureData>> texels;
        const bool needs = source->pixels && std::ranges::any_of(source->textures, [&](const assets::TextureData& t) {
            return !s.find_texture(t);
        });
        if (needs) {
            const auto busy = std::ranges::count_if(s.entries, [](const auto& e) {
                return e.second.reading != nullptr || (e.second.loading && e.second.loading->texels);
            });
            if (static_cast<std::size_t>(busy) < kMostReads) texels = source->pixels->get();
            if (!texels) {
                if (const std::string why = source->pixels->failure(); !why.empty()) {
                    entry.failed = source.get();
                    entry.problem = std::format("textures_incomplete: the textures of {} cannot be shown, because {}", name(), why);
                } else {
                    if (static_cast<std::size_t>(busy) < kMostReads) entry.reading = source->pixels;
                    entry.reading_bytes = need;
                    ++s.stats.reading;
                }
                continue;
            }
        }
        auto made = s.make_version(source, w.model.value, entry.resident.get(), entry.steps, std::move(texels));
        if (!made) {
            entry.steps.clear();
            entry.failed = source.get();
            entry.problem = name() + ": " + made.error().front().message;
            continue;
        }
        entry.loading = std::move(*made);
    }

    s.upload(s.texture_steps, commands, s.config.upload_bytes_per_frame, wrote_buffers);
    for (auto& [handle, entry] : s.entries) {
        if (!entry.loading) continue;
        s.upload(entry.steps, commands, s.config.upload_bytes_per_frame, wrote_buffers);
        if (!entry.steps.empty()) break;  // the allowance is spent
        // A texture another model brought may still be on its way.
        if (!std::ranges::all_of(entry.loading->textures, [](const auto& t) { return t->uploaded; })) continue;
        entry.resident = std::move(entry.loading);  // releases the old version
        entry.resident->texels.reset();
        if (entry.resident->source->pixels) entry.resident->source->pixels->uploaded();
    }
    if (wrote_buffers) commands.barrier(Use::copy_write, kBufferReads);

    s.stats.problems.clear();
    for (const Wanted& w : wanted) {
        const auto it = s.entries.find(w.model);
        if (it == s.entries.end()) continue;
        const Entry& entry = it->second;
        s.report(entry.problem);
        for (const Version* v : {entry.resident.get(), entry.loading.get()}) {
            if (!v) continue;
            for (const auto& texture : v->textures) {
                for (const std::string& text : texture->problems) s.report(text);
            }
            for (const std::string& text : v->problems) s.report(text);
        }
    }

    s.stats.resident_bytes = s.held_bytes();
    s.stats.pending_bytes = pending_of(s.texture_steps);
    s.stats.resident_models = s.stats.loading_models = 0;
    for (const auto& [handle, entry] : s.entries) {
        s.stats.resident_models += entry.resident != nullptr;
        s.stats.loading_models += entry.loading != nullptr;
        s.stats.pending_bytes += pending_of(entry.steps);
        if (entry.wanted_at == s.frame && entry.reading) s.stats.pending_bytes += entry.reading_bytes;
    }
    return {};
}

void AssetGpu::wait_for_reads() {
    for (auto& [handle, entry] : impl_->entries) {
        if (entry.reading) (void)entry.reading->wait();
    }
}

const Model& AssetGpu::model(AssetHandle handle) const {
    const auto it = impl_->entries.find(handle);
    return it != impl_->entries.end() && it->second.resident ? it->second.resident->view : impl_->stand_in->view;
}

const Texture* AssetGpu::texture(AssetHandle handle) const {
    const auto named = impl_->named.find(handle);
    if (named == impl_->named.end()) return nullptr;
    const auto entry = impl_->entries.find(named->second.first);
    if (entry == impl_->entries.end() || !entry->second.resident) return nullptr;
    const Model& model = entry->second.resident->view;
    return named->second.second < model.textures.size() ? &model.textures[named->second.second] : nullptr;
}

const Model& AssetGpu::placeholder() const { return impl_->stand_in->view; }

void AssetGpu::append_rt(std::vector<radiance::RtMesh>& meshes, std::vector<radiance::RtTexture>& textures,
                         std::vector<radiance::RtMaterial>& materials) const {
    std::set<std::uint64_t> appended;  // textures that several models use
    const auto append = [&](const Version& v) {
        for (const Mesh& m : v.view.meshes) {
            meshes.push_back({.id = m.rt_id, .version = m.rt_version, .positions = m.ray->positions, .normals = m.ray->normals,
                              .uvs = m.ray->uvs, .colors = m.ray->colors, .indices = m.ray->indices, .geometries = m.ray->geometries});
        }
        for (std::size_t i = 0; i < v.textures.size(); ++i) {
            const TextureResource& t = *v.textures[i];
            if (!appended.insert(t.rt_id).second) continue;
            // The handle changes whenever the content or its format does, so it serves as the version.
            textures.push_back({.id = v.view.textures[i].rt_id,
                                .version = v.view.textures[i].rt_version,
                                .handle = t.view.handle, .format = t.view.format,
                                .mips = {{t.view.width, t.view.height, {}}}, .address = t.view.address});
        }
        materials.insert(materials.end(), v.rt_materials.begin(), v.rt_materials.end());
    };
    // The placeholder once its texture has been uploaded.
    if (impl_->stand_in_steps.empty()) append(*impl_->stand_in);
    for (const auto& [handle, entry] : impl_->entries) {
        if (entry.resident) append(*entry.resident);
    }
}

const Stats& AssetGpu::stats() const { return impl_->stats; }

std::size_t AssetGpu::texture_cache_entries() const { return impl_->shared.size(); }

}  // namespace aether::asset_gpu
