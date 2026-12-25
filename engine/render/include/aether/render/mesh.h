#pragma once

#include "aether/core/id.h"
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "aether/core/error.h"
#include "aether/core/math.h"
#include "aether/render/material.h"

namespace aether::assets { struct Model; }

namespace aether::scene { class World; }
namespace aether::render {

struct Bounds {
    Vec3 min{}, max{};
    friend bool operator==(const Bounds&, const Bounds&) = default;
};
Bounds merge(const Bounds& a, const Bounds& b);
Bounds transform_bounds(const Mat4& m, const Bounds& b);

// A range of a mesh's triangles with a material of its own.
struct MeshPart {
    std::uint32_t first_index = 0, index_count = 0;
};

// Which joints of the mesh's skin place a vertex: the sum of weight / 65535 * joint * position. The weights add up to 65535.
struct SkinVertex {
    std::array<std::uint16_t, 4> joints{}, weights{65535, 0, 0, 0};
    friend bool operator==(const SkinVertex&, const SkinVertex&) = default;
};
SkinVertex skin_vertex(const std::array<std::uint16_t, 4>& joints, const std::array<float, 4>& weights);  // of any positive sum

// The same surface with fewer triangles over the same vertices, for where the difference cannot be seen.
struct MeshLevel {
    std::vector<std::uint32_t> indices{};
    std::vector<MeshPart> parts{};  // as many as MeshData::parts has, in that order, covering `indices` here
    float error = 0;                // metres, mesh space: how far it may lie from the full detail, as the importer estimates it
};

// Triangles in object space, counter-clockwise seen from the front. What an importer produces.
struct MeshData {
    std::vector<Vec3> positions{};
    std::vector<Vec3> normals{};                    // one per position
    std::vector<std::array<float, 2>> uvs{};        // one per position, or empty
    std::vector<std::array<float, 4>> tangents{};   // one per position, or empty; w is the bitangent's sign
    std::vector<std::uint32_t> indices{};
    std::vector<MeshPart> parts{};                  // empty: one with all indices. Mesh::data() always has them
    std::vector<SkinVertex> skin{};                 // one per position, or empty: nothing bends it
    // One per position, or empty: linear, not sRGB, as glTF has COLOR_0. They multiply the base colour, and alpha the
    // opacity where the material reads alpha. Held to 0 to 1.
    std::vector<std::array<float, 4>> colors{};
    // One per position, or empty: how much of each of the material's layers it is, in parts of any sum (0: the first).
    std::vector<std::array<std::uint8_t, 8>> layer_weights{};
    std::uint32_t weighted_layers = 0;  // of them, how many were given
    std::vector<MeshLevel> levels{};  // coarser ones, the finest of them first, errors never falling. The renderer picks
};

// Immutable and shared by every scene snapshot that shows it. A changed asset is a new Mesh with a new id.
class Mesh {
public:
    // Checks sizes, indices and finiteness.
    static Result<std::shared_ptr<const Mesh>> create(std::string name, MeshData data);

    std::uint64_t id() const { return id_; }  // unique within the process
    const std::string& name() const { return name_; }
    const MeshData& data() const { return data_; }
    const Bounds& bounds() const { return bounds_; }  // without a pose

    struct JointBounds {
        std::uint32_t joint = 0;  // of its skin
        Bounds bounds{};          // of the vertices that it takes part in placing, without a pose
    };
    // Every pose lies within these boxes, each moved by its joint. Empty without a skin.
    const std::vector<JointBounds>& joint_bounds() const { return joint_bounds_; }
    bool vertex_alpha() const { return vertex_alpha_; }  // some colour lets something through

private:
    Mesh() = default;
    std::uint64_t id_ = 0;
    std::string name_;
    MeshData data_;
    Bounds bounds_;
    std::vector<JointBounds> joint_bounds_;
    bool vertex_alpha_ = false;
};

// One piece of a Terrain: a mesh in the terrain's space and a material for each of its parts.
struct TerrainMesh {
    std::uint32_t piece = 0;
    std::shared_ptr<const Mesh> mesh;
    std::vector<SurfaceMaterial> materials;
};

// Where scene extraction finds what references name; see asset_source.h. It is asked on the thread that owns the world and
// must answer at once: with nothing while an asset is still loading or if there is none.
class MeshSource {
public:
    virtual ~MeshSource() = default;
    virtual std::shared_ptr<const Mesh> find_mesh(std::string_view reference) = 0;
    // The meshes of the Terrain of an entity, as they are now.
    virtual std::vector<TerrainMesh> terrain(const scene::World& /*world*/, EntityId /*entity*/) { return {}; }
    // One per part of that mesh, as it was imported; empty: the default material.
    virtual std::vector<SurfaceMaterial> materials_of(std::string_view /*mesh*/) { return {}; }
    virtual std::optional<SurfaceMaterial> find_material(std::string_view /*reference*/) { return std::nullopt; }
    virtual SurfaceTexture find_texture(std::string_view /*reference*/) { return {}; }
    // The pixels behind a SurfaceTexture::model.
    virtual std::shared_ptr<const assets::Model> find_model(std::uint64_t /*model*/) { return nullptr; }
    // Whether something that was not found is still being loaded.
    virtual bool expects(std::string_view /*reference*/) { return false; }
};

// "asset:box", "asset:sphere", "asset:plane", "asset:cylinder", "asset:cone" and "asset:capsule". Each fits a cube of
// 1 m around the origin, so an entity's scale is its size in metres. The plane is horizontal and faces +Y; the others
// stand along Y. Null for any other name.
std::shared_ptr<const Mesh> builtin_mesh(std::string_view reference);
const std::vector<std::string>& builtin_mesh_names();

}  // namespace aether::render
