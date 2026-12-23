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
    texels_ = std::move(texels);
    sky_ = {.kind = kind, .radiance = nits, .version = sky_.version + 1, .width = width, .height = height, .texels = texels_};
}

// Both sides use metres, counter-clockwise front faces, perceptual roughness, nits, and RenderLight's units. A dielectric
// reflects 4% head-on, which is `specular` 1 there.
void RayScene::convert(const RenderScene& s, std::size_t max_lights) {
    // A mesh with any transparent instance is slower to trace for all of them, so those get a copy of their own.
    const auto see_through = [&](const RenderInstance& i) { return s.materials[i.material].opacity < 1; };
    const auto mesh_id = [&](const RenderInstance& i) { return s.meshes[i.mesh]->id() << 1 | (see_through(i) ? 1u : 0u); };
    std::vector<std::array<bool, 2>> used(s.meshes.size());
    for (const RenderInstance& i : s.instances) used[i.mesh][see_through(i) ? 1 : 0] = true;
    meshes_.clear();
    for (std::size_t m = 0; m < s.meshes.size(); ++m) {
        const MeshData& d = s.meshes[m]->data();
        for (std::uint64_t kind = 0; kind < 2; ++kind)
            if (used[m][kind]) meshes_.push_back({.id = s.meshes[m]->id() << 1 | kind, .version = 1, .positions = d.positions, .normals = d.normals, .uvs = d.uvs, .indices = d.indices});
    }
    std::map<MaterialKey, std::uint64_t> ids;
    materials_.clear();
    material_of_.clear();
    for (const SurfaceMaterial& m : s.materials) {
        const MaterialKey key{m.base_color.x, m.base_color.y, m.base_color.z, m.opacity, m.emissive.x, m.emissive.y, m.emissive.z, m.roughness, m.metallic};
        const auto [slot, fresh] = ids.try_emplace(key, 0);
        if (fresh) {
            const auto known = material_ids_.find(key);
            slot->second = known != material_ids_.end() ? known->second : next_material_++;
            materials_.push_back({.id = slot->second, .base_color = m.base_color, .opacity = m.opacity, .emissive = m.emissive, .roughness = m.roughness, .metallic = m.metallic});
        }
        material_of_.push_back(slot->second);
    }
    material_ids_ = std::move(ids);
    instances_.clear();
    for (const RenderInstance& i : s.instances)
        instances_.push_back({.id = i.entity.value, .mesh = mesh_id(i), .materials = std::span(&material_of_[i.material], 1), .transform = i.transform, .cast_shadows = i.cast_shadows});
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
    auto frame = rt_->update(list, {.meshes = meshes_, .materials = materials_, .instances = instances_, .lights = lights_, .sky = sky_, .reset_history = forget});
    if (!frame) {
        scene_ = nullptr;
        return frame;
    }
    waiting_ = frame->stats.waiting_meshes != 0;
    return frame;
}

}  // namespace aether::render
