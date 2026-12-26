#include "aether/render/asset_source.h"

#include <algorithm>
#include <cmath>

#include "aether/assets/database.h"
#include "surface.h"
#include "vec.h"

namespace aether::render {
namespace {

using assets::AssetDatabase, assets::AssetHandle, assets::AssetType;

// An asset inside a model.
struct Found {
    AssetHandle model;
    std::shared_ptr<const assets::Model> content;
    std::uint32_t index = 0;
};
std::optional<Found> find(const AssetDatabase* db, std::string_view reference, AssetType type) {
    if (db == nullptr) return std::nullopt;
    const auto handle = db->find(reference);
    if (!handle) return std::nullopt;
    const auto info = db->info(*handle);
    auto content = db->model(*handle);
    if (!info || !content) return std::nullopt;
    if (info->type == AssetType::model) {
        // An image file is a model with nothing but that texture.
        if (type != AssetType::texture || content->textures.size() != 1 || !content->meshes.empty()) return std::nullopt;
        return Found{*handle, std::move(content), 0};
    }
    const auto index = db->index_of(*handle);
    const auto model = db->find(info->source);
    if (info->type != type || !index || !model) return std::nullopt;
    return Found{*model, std::move(content), *index};
}

// KHR_texture_transform: offset + rotation * (scale * uv).
std::array<float, 6> rows_of(const assets::TextureRef& t) {
    const float c = std::cos(t.rotation), s = std::sin(t.rotation);
    return {c * t.scale.x, s * t.scale.y, t.offset.x, -s * t.scale.x, c * t.scale.y, t.offset.y};
}

SurfaceMaterial surface_of(const Found& f, const assets::MaterialData& m) {
    SurfaceMaterial out{.base_color = m.base_color, .opacity = m.opacity, .emissive = m.emissive_color * m.emissive_nits, .roughness = m.roughness, .metallic = m.metallic,
                        .double_sided = m.double_sided, .normal_scale = m.normal_scale, .occlusion_strength = m.occlusion_strength};
    const auto use = [&](SurfaceMaterial::Slot slot, const assets::TextureRef& t) {
        if (t.texture < 0 || static_cast<std::size_t>(t.texture) >= f.content->textures.size()) return;
        out.textures[slot] = {f.model.value, static_cast<std::uint32_t>(t.texture)};
        out.uv_transforms[slot] = rows_of(t);
        out.wants_second_uvs |= t.uv_set != 0;
    };
    use(SurfaceMaterial::base, m.base_color_texture);
    use(SurfaceMaterial::surface, m.metallic_roughness_texture);
    use(SurfaceMaterial::normal, m.normal_texture);
    use(SurfaceMaterial::light, m.emissive_texture);
    use(SurfaceMaterial::occlusion, m.occlusion_texture);
    set_alpha(out, m.alpha_mode, m.alpha_cutoff);
    if (const float all = luminance(out.emissive); all > 0 && out.textures[SurfaceMaterial::light]) out.emissive_texture_mean = std::clamp(luminance(m.hit.emissive_nits) / all, 0.0f, 1.0f);
    if (m.unlit) out.set_unlit();
    return out;
}

}  // namespace

std::shared_ptr<const Mesh> AssetSource::find_mesh(std::string_view reference) {
    const AssetDatabase* db = database_();
    const auto found = find(db, reference, AssetType::mesh);
    if (!found || found->index >= found->content->meshes.size()) return nullptr;
    const AssetHandle handle = *db->find(reference);
    const auto info = db->info(handle);
    Entry& entry = meshes_[handle.value];
    if (entry.mesh && entry.content == info->content_hash) return entry.mesh;

    const assets::MeshData& from = found->content->meshes[found->index];
    MeshData data;
    data.positions.assign(from.positions.begin(), from.positions.end());
    data.normals.assign(from.normals.begin(), from.normals.end());
    data.tangents.assign(from.tangents.begin(), from.tangents.end());
    data.uvs.reserve(from.uv0.size());
    for (const assets::Vec2& uv : from.uv0) data.uvs.push_back({uv.x, uv.y});
    data.colors.assign(from.colors.begin(), from.colors.end());
    if (from.joints.size() == from.positions.size() && from.weights.size() == from.positions.size()) {
        data.skin.reserve(from.joints.size());
        for (std::size_t i = 0; i < from.joints.size(); ++i) data.skin.push_back(skin_vertex(from.joints[i], from.weights[i]));
    }
    for (const assets::Submesh& s : from.submeshes) {
        const assets::Lod& full = s.lods.front();
        data.parts.push_back({static_cast<std::uint32_t>(data.indices.size()), full.index_count});
        const auto first = from.indices.begin() + full.index_offset;
        data.indices.insert(data.indices.end(), first, first + full.index_count);
    }
    // Level k of the mesh is level k of every submesh, or its coarsest one.
    std::size_t levels = 1;
    for (const assets::Submesh& s : from.submeshes) levels = std::max(levels, s.lods.size());
    for (std::size_t k = 1; k < levels; ++k) {
        MeshLevel level;
        for (const assets::Submesh& s : from.submeshes) {
            const assets::Lod& lod = s.lods[std::min(k, s.lods.size() - 1)];
            level.parts.push_back({static_cast<std::uint32_t>(level.indices.size()), lod.index_count});
            const auto first = from.indices.begin() + lod.index_offset;
            level.indices.insert(level.indices.end(), first, first + lod.index_count);
            level.error = std::max(level.error, lod.error);
        }
        data.levels.push_back(std::move(level));
    }
    auto made = Mesh::create(info->ref, std::move(data));
    if (!made) return nullptr;
    entry = {info->content_hash, std::move(*made)};
    return entry.mesh;
}

std::vector<SurfaceMaterial> AssetSource::materials_of(std::string_view mesh) {
    std::vector<SurfaceMaterial> out;
    const auto found = find(database_(), mesh, AssetType::mesh);
    if (!found || found->index >= found->content->meshes.size()) return out;
    const auto& materials = found->content->materials;
    for (const assets::Submesh& s : found->content->meshes[found->index].submeshes)
        out.push_back(surface_of(*found, s.material >= 0 && static_cast<std::size_t>(s.material) < materials.size() ? materials[static_cast<std::size_t>(s.material)] : assets::MaterialData{}));
    return out;
}

std::optional<SurfaceMaterial> AssetSource::find_material(std::string_view reference) {
    const auto found = find(database_(), reference, AssetType::material);
    if (!found || found->index >= found->content->materials.size()) return std::nullopt;
    return surface_of(*found, found->content->materials[found->index]);
}

SurfaceTexture AssetSource::find_texture(std::string_view reference) {
    const auto found = find(database_(), reference, AssetType::texture);
    if (!found || found->index >= found->content->textures.size()) return {};
    return {found->model.value, found->index};
}

std::shared_ptr<const assets::Model> AssetSource::find_model(std::uint64_t model) {
    const AssetDatabase* db = database_();
    return db != nullptr ? db->model(AssetHandle{model}) : nullptr;
}

bool AssetSource::expects(std::string_view reference) {
    const AssetDatabase* db = database_();
    if (db == nullptr || reference.empty() || db->pending() == 0) return false;
    if (reference.starts_with("asset:")) reference.remove_prefix(6);
    const auto source = db->find(reference.substr(0, reference.find('#')));  // its parts have no names before it is there
    const auto info = source ? db->info(*source) : std::nullopt;
    return info && info->importing;
}

}  // namespace aether::render
