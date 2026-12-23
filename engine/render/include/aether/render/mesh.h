#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "aether/core/error.h"
#include "aether/core/math.h"

namespace aether::render {

struct Bounds {
    Vec3 min{}, max{};
    friend bool operator==(const Bounds&, const Bounds&) = default;
};
Bounds merge(const Bounds& a, const Bounds& b);
Bounds transform_bounds(const Mat4& m, const Bounds& b);

// Triangles in object space, counter-clockwise seen from the front. What an importer produces.
struct MeshData {
    std::vector<Vec3> positions{};
    std::vector<Vec3> normals{};                    // one per position
    std::vector<std::array<float, 2>> uvs{};        // one per position, or empty
    std::vector<std::array<float, 4>> tangents{};   // one per position, or empty; w is the bitangent's sign
    std::vector<std::uint32_t> indices{};
};

// Immutable and shared by every scene snapshot that shows it. A changed asset is a new Mesh with a new id.
class Mesh {
public:
    // Checks sizes, indices and finiteness.
    static Result<std::shared_ptr<const Mesh>> create(std::string name, MeshData data);

    std::uint64_t id() const { return id_; }  // unique within the process
    const std::string& name() const { return name_; }
    const MeshData& data() const { return data_; }
    const Bounds& bounds() const { return bounds_; }

private:
    Mesh() = default;
    std::uint64_t id_ = 0;
    std::string name_;
    MeshData data_;
    Bounds bounds_;
};

// Where scene extraction finds meshes. The asset registry implements this; it is asked on the thread that owns the
// world and must answer at once: null while an asset is still loading or if there is none.
class MeshSource {
public:
    virtual ~MeshSource() = default;
    virtual std::shared_ptr<const Mesh> find_mesh(std::string_view reference) = 0;
};

// "asset:box", "asset:sphere", "asset:plane", "asset:cylinder", "asset:cone" and "asset:capsule". Each fits a cube of
// 1 m around the origin, so an entity's scale is its size in metres. The plane is horizontal and faces +Y; the others
// stand along Y. Null for any other name.
std::shared_ptr<const Mesh> builtin_mesh(std::string_view reference);
const std::vector<std::string>& builtin_mesh_names();

}  // namespace aether::render
