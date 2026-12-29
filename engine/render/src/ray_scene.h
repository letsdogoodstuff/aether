#pragma once

// Feeds the ray-tracing scene, which shadows and global illumination share, from render scenes.

#include <array>
#include <map>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

#include "aether/radiance/rt_scene.h"
#include "aether/render/render_scene.h"
#include "falls.h"
#include "posed.h"
#include "shape_watch.h"

namespace aether::render {

// A normalized scan can have a multiplier far brighter than its paint.
// While it streams, use its last mip instead of multiplying by white.
Vec3 ray_base_color(const RenderScene& scene, const SurfaceMaterial& material, bool resident);

class RayScene {
public:
    static Result<RayScene> create(rhi::Device& device);

    // Textures that are on the GPU by now, by SurfaceTexture::model and index. Materials do without the others.
    using Textures = std::map<std::pair<std::uint64_t, std::uint32_t>, radiance::RtTexture>;
    void set_textures(Textures textures);

    // The sky that rays see when they hit nothing. Texels as in radiance::RtSky; may be empty for a uniform sky.
    void set_sky(radiance::RtSky::Kind kind, Vec3 nits, std::uint32_t width = 0, std::uint32_t height = 0, std::vector<std::array<float, 4>> texels = {}, float diffuse = 1);
    // The same from a texture, as RtSky::handle says. Call it whenever the content has changed.
    void set_sky(rhi::TextureHandle panorama, std::uint32_t width, std::uint32_t height, float diffuse);

    // Meshes that no instance shows yet, but one will: their structures are made now, and built() says when.
    void set_ahead(std::vector<std::shared_ptr<const Mesh>> meshes);
    bool built(const Mesh& mesh) const { return rt_->built(mesh.id() << 2); }  // as it is traced for what lets no light through

    // Once per frame in which rays are traced; cheap if nothing changed. Submit the list. With `forget`, whoever keeps
    // light over time is told to start over. `posed` has been prepared for that scene, in this list or before.
    Result<radiance::RtFrame> update(rhi::CommandList& list, const std::shared_ptr<const RenderScene>& scene, const Posed& posed, std::size_t max_lights, bool forget, float spill = 1);

    // Where something that throws shadows has come, gone, moved, changed its shape or how much light it lets through, before and after, in all
    // updates since the last call. `anywhere`: more than can be told.
    struct Moved {
        std::vector<Bounds> boxes;
        bool anywhere = false;
    };
    Moved take_moved() { return std::exchange(moved_, {}); }

    // Some meshes did not fit the build budget of the last update.
    bool waiting() const { return waiting_; }
    bool holds(const std::shared_ptr<const RenderScene>& scene) const { return scene_ == scene && !waiting_; }

    const radiance::RtScene& rt() const { return *rt_; }

private:
    void convert(const RenderScene& scene, const Posed& posed, std::size_t max_lights);
    void convert_figures(const RenderScene& scene, const Posed& posed, std::uint64_t hidden, std::uint64_t absent);

    std::unique_ptr<radiance::RtScene> rt_;  // in one place, since the GI refers to it
    std::shared_ptr<const RenderScene> scene_;
    std::vector<std::shared_ptr<const Mesh>> ahead_;
    bool waiting_ = false;
    float spill_ = 1;
    void note_moved(const radiance::RtFrame& frame);
    Moved moved_{.boxes = {}, .anywhere = true};
    std::vector<std::pair<std::uint64_t, bool>> casts_;  // RtInstance::id, and whether it throws a shadow, as of the last update

    std::unordered_map<SurfaceMaterial, std::uint64_t, SurfaceMaterialHash> material_ids_;  // the same number while a material looks the same
    std::uint64_t next_material_ = 1;
    std::vector<std::uint64_t> material_of_;  // by index in the render scene
    Textures textures_;
    std::vector<radiance::RtTexture> texture_list_;
    std::vector<std::vector<radiance::RtGeometry>> parts_;      // of meshes_
    std::vector<std::vector<std::uint64_t>> part_materials_;    // of instances_
    // One BLAS for all parts of a figure that light treats alike.
    struct Group {
        std::vector<radiance::RtPosedGeometry> geometries;
        std::vector<std::uint64_t> materials;
        std::vector<std::array<float, 4>> colors;  // as RtMesh::colors of a posed mesh
        std::uint64_t layout = 0, version = 0;
        ShapeWatch shape;
        std::vector<bool> visible, built;  // by geometry: now, and when the BLAS was last built
        bool used = false;
    };
    std::map<std::uint64_t, Group> groups_;  // by RtMesh::id
    // Where the triangles of a part are that hangs on one joint as a whole: three corners each. None if it bends.
    struct Stiff {
        std::uint32_t joint = 0;
        std::vector<Vec3> corners;
        bool used = false;
    };
    const Stiff& stiff(const Mesh& mesh, std::size_t part);
    std::map<std::pair<std::uint64_t, std::size_t>, Stiff> stiff_;  // by Mesh::id and part, of those that glow
    // Water that falls: a mesh of its own for each entity, whose vertices say how white it is there, and another for where it is level.
    struct Sheet {
        std::vector<std::array<float, 4>> colors;
        std::uint64_t mesh = 0, version = 0;
        std::uint64_t ground = 0;  // of a sheet of ground: what it was made of; 0: of falling water
        bool used = false;
    };
    // Ground (SurfaceMaterial::layers) as rays see it: a colour for each vertex of one part of a mesh.
    struct Ground {
        std::vector<std::array<float, 4>> colors;
        Vec3 emissive{};
        float roughness = 0;
        std::uint64_t key = 0;
        bool used = false;
    };
    const Ground& ground(const Mesh& mesh, std::size_t part, const SurfaceMaterial& m);
    std::unordered_map<std::uint64_t, Ground> grounds_;
    Falls falls_;
    std::unordered_map<std::uint64_t, Sheet> sheets_;  // by RtInstance::id
    std::vector<Bounds> boxes_;
    std::vector<radiance::RtMesh> meshes_;
    std::vector<radiance::RtMaterial> materials_;
    std::vector<radiance::RtInstance> instances_;
    std::vector<radiance::RtLight> lights_;
    std::vector<std::array<float, 4>> texels_;
    radiance::RtSky sky_;
};

}  // namespace aether::render
