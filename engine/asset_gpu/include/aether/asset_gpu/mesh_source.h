#pragma once

// render::MeshSource over the asset database, so that "models/lamp.glb#mesh/shade" in a
// MeshRenderer is found by scene extraction. Full detail, all submeshes, CPU data.

#include <functional>
#include <map>
#include <memory>
#include <string>

#include "aether/assets/database.h"
#include "aether/render/mesh.h"

namespace aether::asset_gpu {

class AssetMeshSource final : public render::MeshSource {
public:
    // `database` may return null while there is none. Call find_mesh on the database's thread.
    explicit AssetMeshSource(std::function<const assets::AssetDatabase*()> database) : database_(std::move(database)) {}

    // The same object until the mesh's content changes; null while loading or if there is none.
    std::shared_ptr<const render::Mesh> find_mesh(std::string_view reference) override;

private:
    struct Entry {
        std::string content_hash;
        std::shared_ptr<const render::Mesh> mesh;
    };
    std::function<const assets::AssetDatabase*()> database_;
    std::map<assets::AssetHandle, Entry> cache_;
};

}  // namespace aether::asset_gpu
