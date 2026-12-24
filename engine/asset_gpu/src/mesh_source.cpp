#include "aether/asset_gpu/mesh_source.h"

namespace aether::asset_gpu {

std::shared_ptr<const render::Mesh> AssetMeshSource::find_mesh(std::string_view reference) {
    const assets::AssetDatabase* db = database_();
    if (!db) return nullptr;
    const auto handle = db->find(reference);
    if (!handle) return nullptr;
    const auto info = db->info(*handle);
    const auto model = db->model(*handle);
    const auto index = db->index_of(*handle);
    if (!info || info->type != assets::AssetType::mesh || !model || !index || *index >= model->meshes.size()) return nullptr;
    Entry& entry = cache_[*handle];
    if (entry.mesh && entry.content_hash == info->content_hash) return entry.mesh;

    const assets::MeshData& source = model->meshes[*index];
    render::MeshData data;
    data.positions.assign(source.positions.begin(), source.positions.end());
    data.normals.assign(source.normals.begin(), source.normals.end());
    data.tangents.assign(source.tangents.begin(), source.tangents.end());
    data.uvs.reserve(source.uv0.size());
    for (const assets::Vec2& uv : source.uv0) data.uvs.push_back({uv.x, uv.y});
    data.colors.assign(source.colors.begin(), source.colors.end());
    for (const assets::Submesh& submesh : source.submeshes) {
        const assets::Lod& full = submesh.lods.front();
        const auto first = source.indices.begin() + full.index_offset;
        data.indices.insert(data.indices.end(), first, first + full.index_count);
    }
    auto made = render::Mesh::create(std::string(info->ref), std::move(data));
    if (!made) return nullptr;
    entry = {info->content_hash, std::move(*made)};
    return entry.mesh;
}

}  // namespace aether::asset_gpu
