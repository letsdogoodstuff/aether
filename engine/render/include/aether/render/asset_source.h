#pragma once

// What references like "models/lamp.glb#mesh/shade" name, in the renderer's own form: full detail, one part per submesh,
// with the materials as imported.

#include <functional>
#include <map>
#include <string>

#include "aether/render/mesh.h"

namespace aether::assets { class AssetDatabase; }

namespace aether::render {

class AssetSource final : public MeshSource {
public:
    // `database` may return null while there is none. Use on the database's thread.
    explicit AssetSource(std::function<const assets::AssetDatabase*()> database) : database_(std::move(database)) {}

    // The same object until the mesh's content changes.
    std::shared_ptr<const Mesh> find_mesh(std::string_view reference) override;
    std::vector<SurfaceMaterial> materials_of(std::string_view mesh) override;
    std::optional<SurfaceMaterial> find_material(std::string_view reference) override;
    SurfaceTexture find_texture(std::string_view reference) override;
    std::shared_ptr<const assets::Model> find_model(std::uint64_t model) override;
    bool expects(std::string_view reference) override;

private:
    struct Entry {
        std::string content;
        std::shared_ptr<const Mesh> mesh;
    };
    std::function<const assets::AssetDatabase*()> database_;
    std::map<std::uint64_t, Entry> meshes_;  // by asset handle
};

}  // namespace aether::render
