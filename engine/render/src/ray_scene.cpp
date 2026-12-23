#include "ray_scene.h"

#include <algorithm>

namespace aether::render {
using namespace radiance;

Result<RayScene> RayScene::create(rhi::Device& device) {
    auto rt = RtScene::create(device);
    if (!rt) return fail(std::move(rt.error()));
    RayScene out;
    out.rt_ = std::make_unique<RtScene>(std::move(*rt));
    return out;
}

void RayScene::set_sky(RtSky::Kind kind, Vec3 nits, std::uint32_t width, std::uint32_t height, std::vector<std::array<float, 4>> texels) {
    if (sky_.handle) scene_ = nullptr;  // its tables name a texture that may go now
    texels_ = std::move(texels);
    sky_ = {.kind = kind, .radiance = nits, .version = sky_.version + 1, .width = width, .height = height, .texels = texels_};
}

void RayScene::set_sky(rhi::TextureHandle panorama, std::uint32_t width, std::uint32_t height) {
    if (sky_.handle && sky_.handle != panorama) scene_ = nullptr;
    texels_.clear();
    sky_ = {.kind = RtSky::Kind::panorama, .version = sky_.version + 1, .width = width, .height = height, .handle = panorama};
}

void RayScene::set_textures(Textures textures) {
    textures_ = std::move(textures);
    texture_list_.clear();
    for (const auto& [key, texture] : textures_) texture_list_.push_back(texture);
    scene_ = nullptr;  // materials name them
}

// Both sides use metres, counter-clockwise front faces, perceptual roughness, nits, and RenderLight's units. A dielectric
// reflects 4% head-on, which is `specular` 1 there. Rays see neither normal nor occlusion textures.
void RayScene::convert(const RenderScene& s, std::size_t max_lights) {
    std::unordered_map<SurfaceMaterial, std::uint64_t, SurfaceMaterialHash> ids;
    materials_.clear();
    material_of_.clear();
    const auto texture = [&](const SurfaceTexture& t) {
        const auto it = textures_.find({t.model, t.index});
        return it == textures_.end() ? std::uint64_t{0} : it->second.id;
    };
    const auto add = [&](const SurfaceMaterial& m) {
        const auto [slot, fresh] = ids.try_emplace(m, 0);
        if (fresh) {
            const auto known = material_ids_.find(m);
            slot->second = known != material_ids_.end() ? known->second : next_material_++;
            RtMaterial out{.id = slot->second, .base_color = m.base_color, .opacity = m.opacity, .emissive = m.emissive, .emissive_lights = m.emissive_lights, .roughness = m.roughness, .metallic = m.metallic,
                           .alpha_cutoff = m.alpha_cutoff, .base_color_texture = texture(m.textures[SurfaceMaterial::base]), .surface_texture = texture(m.textures[SurfaceMaterial::surface]),
                           .emissive_texture = texture(m.textures[SurfaceMaterial::light]), .emissive_texture_mean = m.emissive_texture_mean, .uv_transform = m.uv_transform_for_rays()};
            // There, a surface of full opacity without a cutoff does not look at its texture's alpha.
            if (m.reads_alpha && m.alpha_cutoff < 0 && out.base_color_texture != 0) out.opacity = std::min(m.opacity, 0.9999f);
            materials_.push_back(out);
        }
        return slot->second;
    };
    for (const SurfaceMaterial& m : s.materials) material_of_.push_back(add(m));

    // One instance per entity, with a material for each part of its mesh. A part that is not drawn lets every ray through.
    struct Whole { const RenderInstance* first; bool see_through; std::vector<std::uint64_t> materials; };
    std::vector<Whole> wholes;
    std::unordered_map<EntityId, std::size_t> of_entity;
    for (const RenderInstance& i : s.instances) {
        const auto [slot, fresh] = of_entity.try_emplace(i.entity, wholes.size());
        if (fresh) wholes.push_back({&i, false, std::vector<std::uint64_t>(s.meshes[i.mesh]->data().parts.size())});
        Whole& w = wholes[slot->second];
        w.materials[i.part] = material_of_[i.material];
        w.see_through |= s.materials[i.material].see_through();
    }
    for (Whole& w : wholes)
        for (std::uint64_t& m : w.materials)
            if (m == 0) {
                m = add({.opacity = 0});
                w.see_through = true;
            }
    material_ids_ = std::move(ids);

    // A mesh with any transparent instance is slower to trace for all of them, so those get a copy of their own.
    const auto mesh_id = [&](std::uint32_t mesh, bool see_through) { return s.meshes[mesh]->id() << 1 | (see_through ? 1u : 0u); };
    std::vector<std::array<bool, 2>> used(s.meshes.size());
    for (const Whole& w : wholes) used[w.first->mesh][w.see_through ? 1 : 0] = true;
    meshes_.clear();
    parts_.clear();
    parts_.reserve(s.meshes.size());
    for (std::uint32_t m = 0; m < s.meshes.size(); ++m) {
        const MeshData& d = s.meshes[m]->data();
        std::vector<RtGeometry>& parts = parts_.emplace_back();
        for (const MeshPart& p : d.parts) parts.push_back({p.first_index, p.index_count});
        for (const bool see_through : {false, true})
            if (used[m][see_through ? 1 : 0])
                meshes_.push_back({.id = mesh_id(m, see_through), .version = 1, .positions = d.positions, .normals = d.normals, .uvs = d.uvs, .indices = d.indices, .geometries = parts});
    }
    instances_.clear();
    part_materials_.clear();
    part_materials_.reserve(wholes.size());
    for (Whole& w : wholes) {
        part_materials_.push_back(std::move(w.materials));
        instances_.push_back({.id = w.first->entity.value, .mesh = mesh_id(w.first->mesh, w.see_through), .materials = part_materials_.back(), .transform = w.first->transform, .cast_shadows = w.first->cast_shadows, .camera_visible = w.first->camera_visible});
    }
    lights_.clear();
    for (const RenderLight& l : s.lights) {
        if (lights_.size() == max_lights) break;
        RtLight out{.id = l.entity.value << 2 | static_cast<std::uint64_t>(l.type), .cast_shadows = l.cast_shadows, .two_sided = l.two_sided, .position = l.position,
                    .direction = l.direction, .right = l.right, .up = l.up, .color = l.color, .intensity = l.intensity, .range = l.range, .radius = l.radius,
                    .cos_inner = l.cos_inner, .cos_outer = l.cos_outer, .half_width = l.half_width, .half_height = l.half_height};
        switch (l.type) {
            case LightType::directional: out.type = RtLightType::directional; break;
            case LightType::point: out.type = RtLightType::point; break;
            case LightType::spot: out.type = RtLightType::spot; break;
            case LightType::rect: out.type = RtLightType::rect; break;
        }
        lights_.push_back(out);
    }
}

Result<RtFrame> RayScene::update(rhi::CommandList& list, const std::shared_ptr<const RenderScene>& scene, std::size_t max_lights, bool forget) {
    if (scene_ != scene) {
        convert(*scene, max_lights);
        scene_ = scene;  // keeps the memory that the spans point to
    }
    auto frame = rt_->update(list, {.meshes = meshes_, .textures = texture_list_, .materials = materials_, .instances = instances_, .lights = lights_, .sky = sky_, .reset_history = forget});
    if (!frame) {
        scene_ = nullptr;
        return frame;
    }
    waiting_ = frame->stats.waiting_meshes != 0;
    return frame;
}

}  // namespace aether::render
