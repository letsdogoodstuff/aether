#include "aether/render/render_scene.h"

#include <algorithm>
#include <array>
#include <numbers>

#include "atmosphere.h"
#include "vec.h"

namespace aether::render {
namespace {

constexpr std::size_t kMaxIssues = 20;
constexpr float kPi = std::numbers::pi_v<float>;

// The rotation of a transform as a rigid frame at its position, whatever its scale.
Mat4 rigid(const Mat4& m) {
    const Vec3 back = unit(column(m, 2), {0, 0, 1});
    const Vec3 right = unit(cross(column(m, 1), back), std::fabs(back.y) < 0.9f ? unit(cross({0, 1, 0}, back), {1, 0, 0}) : Vec3{1, 0, 0});
    const Vec3 up = cross(back, right);
    Mat4 out;
    out.m = {right.x, right.y, right.z, 0, up.x, up.y, up.z, 0, back.x, back.y, back.z, 0, m.m[12], m.m[13], m.m[14], 1};
    return out;
}

Bounds light_bounds(const RenderLight& l) {
    const Vec3 r{l.range, l.range, l.range};
    return {l.position - r, l.position + r};
}

Vec3 scaled_color(const Vec3& color, float by) { return color * by; }

float opacity_of(const scene::Material& m) {
    switch (m.alpha_mode) {
        case scene::AlphaMode::opaque: return 1;
        case scene::AlphaMode::mask: return m.opacity >= m.alpha_cutoff ? 1.0f : 0.0f;
        case scene::AlphaMode::blend: return m.opacity;
    }
    return 1;
}

struct MaterialHash {
    std::size_t operator()(const SurfaceMaterial& m) const {
        std::size_t h = 0;
        for (const float f : {m.base_color.x, m.base_color.y, m.base_color.z, m.opacity, m.emissive.x, m.emissive.y, m.emissive.z, m.roughness, m.metallic, m.double_sided ? 1.0f : 0.0f})
            h = h * 1099511628211u + std::hash<float>{}(f);
        return h;
    }
};

}  // namespace

const RenderCamera* RenderScene::camera(EntityId entity) const {
    const auto it = std::ranges::find(cameras, entity, &RenderCamera::entity);
    return it == cameras.end() ? nullptr : &*it;
}
const RenderCamera* RenderScene::default_camera() const {
    const auto it = std::ranges::find(cameras, true, &RenderCamera::active);
    if (it != cameras.end()) return &*it;
    return cameras.empty() ? nullptr : &cameras.front();
}

std::shared_ptr<const RenderScene> Extractor::extract(const scene::World& world, std::uint64_t revision, std::uint64_t tick) {
    auto scene = std::make_shared<RenderScene>();
    RenderScene& out = *scene;
    out.revision = revision;
    out.tick = tick;
    if (last_ && tick < last_->tick) reset();
    if (last_ && tick > last_->tick) {
        before_.clear();
        for (const RenderInstance& i : last_->instances) before_.emplace(i.entity, i.transform);
        for (const RenderCamera& c : last_->cameras) before_.emplace(c.entity, c.transform);
    }
    const auto issue = [&](EntityId entity, std::string message) {
        ++out.issue_count;
        if (out.issues.size() < kMaxIssues) out.issues.push_back({entity, std::move(message)});
    };
    const auto earlier = [&](EntityId id, const Mat4& now) {
        const auto it = before_.find(id);
        return it == before_.end() ? now : it->second;
    };

    std::unordered_map<std::string, std::uint32_t> mesh_numbers;  // by reference; kMissing if there is none
    constexpr std::uint32_t kMissing = ~0u;
    std::unordered_map<SurfaceMaterial, std::uint32_t, MaterialHash> material_numbers;
    const RenderLight* brightest = nullptr;
    std::vector<RenderLight> directional, local;
    std::optional<scene::SkyLight> sky;

    for (const auto& [id, transform] : world.world_transforms()) {
        if (const auto* m = world.get<scene::MeshRenderer>(id); m && m->visible) {
            auto [slot, fresh] = mesh_numbers.try_emplace(m->mesh, kMissing);
            if (fresh) {
                auto mesh = builtin_mesh(m->mesh);
                if (!mesh && meshes_ != nullptr) mesh = meshes_->find_mesh(m->mesh);
                if (mesh) {
                    slot->second = static_cast<std::uint32_t>(out.meshes.size());
                    out.meshes.push_back(std::move(mesh));
                }
            }
            if (slot->second == kMissing) {
                issue(id, m->mesh.empty() ? "MeshRenderer.mesh is empty, so nothing is drawn" : "mesh '" + m->mesh.substr(0, 100) + "' is not available, so nothing is drawn");
            } else {
                SurfaceMaterial material;
                if (const auto* own = world.get<scene::Material>(id)) {
                    material = {.base_color = own->base_color, .opacity = opacity_of(*own), .emissive = scaled_color(own->emissive_color, own->emissive_nits),
                                .roughness = own->roughness, .metallic = own->metallic, .double_sided = own->double_sided};
                    if (own->alpha_mode == scene::AlphaMode::opaque && own->opacity < 1) issue(id, "opacity has no effect while alpha_mode is opaque; use blend or mask");
                    if (!own->base_color_texture.empty() || !own->normal_texture.empty() || !own->metallic_roughness_texture.empty() || !own->emissive_texture.empty())
                        issue(id, "textures are not supported yet; the material's constants are shown");
                }
                if (!m->material.empty()) issue(id, "material assets are not supported yet; the entity's own Material is shown");
                if (material.opacity > 0) {  // else masked away, or fully transparent
                    const auto number = material_numbers.try_emplace(material, static_cast<std::uint32_t>(out.materials.size()));
                    if (number.second) out.materials.push_back(material);
                    out.instances.push_back({.entity = id, .mesh = slot->second, .material = number.first->second, .cast_shadows = m->cast_shadows,
                                             .transform = transform, .previous_transform = earlier(id, transform),
                                             .bounds = transform_bounds(transform, out.meshes[slot->second]->bounds())});
                }
            }
        }
        if (const auto* c = world.get<scene::Camera>(id)) {
            const Mat4 frame = rigid(transform);
            out.cameras.push_back({.entity = id, .transform = frame, .previous_transform = earlier(id, frame),
                                   .orthographic = c->projection == scene::Projection::orthographic, .fov_y = c->fov_y, .ortho_height = c->ortho_height,
                                   .near_plane = c->near_plane, .far_plane = c->far_plane, .ev100 = c->exposure_ev100, .active = c->active});
        }
        // Lights have the entity's position and rotation; its scale does not change them.
        const auto light = [&](LightType type) {
            const Mat4 frame = rigid(transform);
            RenderLight l;
            l.entity = id;
            l.type = type;
            l.position = column(frame, 3);
            l.right = column(frame, 0);
            l.up = column(frame, 1);
            l.direction = column(frame, 2) * -1;
            return l;
        };
        if (const auto* d = world.get<scene::DirectionalLight>(id)) {
            RenderLight l = light(LightType::directional);
            l.color = d->color;
            l.intensity = d->lux;
            l.radius = d->angular_diameter / 2;
            l.cast_shadows = d->cast_shadows;
            if (l.intensity > 0) directional.push_back(l);
        }
        if (const auto* p = world.get<scene::PointLight>(id)) {
            RenderLight l = light(LightType::point);
            l.color = p->color;
            l.intensity = p->lumens / (4 * kPi);
            l.range = p->range;
            l.radius = p->source_radius;
            l.cast_shadows = p->cast_shadows;
            if (l.intensity > 0) local.push_back(l);
        }
        if (const auto* s = world.get<scene::SpotLight>(id)) {
            RenderLight l = light(LightType::spot);
            l.color = s->color;
            l.cos_outer = std::cos(s->outer_angle);
            // A hard edge still needs a width to divide by.
            l.cos_inner = std::max(std::cos(s->inner_angle), l.cos_outer + 1e-4f);
            // The smooth step between the angles passes half the light, so the cone holds exactly the given flux.
            l.intensity = s->lumens / (2 * kPi * ((1 - l.cos_inner) + (l.cos_inner - l.cos_outer) / 2));
            l.range = s->range;
            l.radius = s->source_radius;
            l.cast_shadows = s->cast_shadows;
            if (l.intensity > 0) local.push_back(l);
        }
        if (const auto* r = world.get<scene::RectLight>(id)) {
            RenderLight l = light(LightType::rect);
            l.color = r->color;
            l.intensity = r->nits;
            l.half_width = r->width / 2;
            l.half_height = r->height / 2;
            l.range = r->range;
            l.two_sided = r->two_sided;
            l.cast_shadows = r->cast_shadows;
            if (l.intensity > 0) local.push_back(l);
        }
        if (const auto* s = world.get<scene::SkyLight>(id)) {
            if (sky) issue(id, "there is already a SkyLight; this one is ignored");
            else {
                sky = *s;
                if (!s->environment.empty()) issue(id, "environment maps are not supported yet; a uniform sky with SkyLight.nits and color is shown");
            }
        }
    }

    // Draws are grouped by mesh.
    std::ranges::sort(out.instances, {}, [](const RenderInstance& i) { return std::pair(i.mesh, i.entity); });
    std::ranges::sort(out.cameras, {}, &RenderCamera::entity);
    std::ranges::sort(directional, {}, [](const RenderLight& l) { return std::pair(-l.intensity * luminance(l.color), l.entity); });
    std::ranges::sort(local, {}, &RenderLight::entity);
    out.lights = std::move(directional);
    out.lights.insert(out.lights.end(), local.begin(), local.end());
    brightest = out.sun();

    if (sky) {
        const bool lit = sky->nits > 0 && luminance(sky->color) > 0, computed = brightest != nullptr && sky->environment.empty();
        out.sky.kind = !lit ? RenderSky::Kind::none : computed ? RenderSky::Kind::atmosphere : RenderSky::Kind::uniform;
        out.sky.color = sky->color;
        out.sky.nits = sky->nits;
    } else if (brightest != nullptr) {
        out.sky.kind = RenderSky::Kind::atmosphere;
    }
    if (out.sky.kind == RenderSky::Kind::atmosphere) {
        // What is authored holds with the sun overhead. Without a computed atmosphere it holds as it is.
        RenderLight& sun = out.lights.front();
        const float sine = -sun.direction.y;
        const atmosphere::Sunlight light = atmosphere::sunlight(sine, sun.radius);
        const Vec3 overhead = atmosphere::transmittance(1), lux = sun.color * sun.intensity;
        out.sky.above_air = {lux.x / overhead.x, lux.y / overhead.y, lux.z / overhead.z};
        out.sky.disk = {lux.x * light.whole.x, lux.y * light.whole.y, lux.z * light.whole.z};
        sun.color = {sun.color.x * light.visible.x, sun.color.y * light.visible.y, sun.color.z * light.visible.z};
        if (luminance(sun.color) <= 0) sun.cast_shadows = false;
    }

    if (last_) {
        const RenderScene& old = *last_;
        out.all_changed = false;
        const auto same_sun = [&] {
            const RenderLight *a = out.sun(), *b = old.sun();
            return (a == nullptr) == (b == nullptr) && (a == nullptr || *a == *b);
        };
        out.distant_light_changed = !same_sun() || !(out.sky == old.sky);
        std::unordered_map<EntityId, const RenderInstance*> were;
        for (const RenderInstance& i : old.instances) were.emplace(i.entity, &i);
        for (const RenderInstance& i : out.instances) {
            const auto it = were.find(i.entity);
            if (it == were.end()) {
                out.changes.push_back({ChangedRegion::Kind::added, i.entity, i.bounds});
                continue;
            }
            const RenderInstance& o = *it->second;
            if (!(o.transform == i.transform) || old.meshes[o.mesh] != out.meshes[i.mesh] || o.cast_shadows != i.cast_shadows)
                out.changes.push_back({ChangedRegion::Kind::moved, i.entity, merge(o.bounds, i.bounds)});
            else if (!(old.materials[o.material] == out.materials[i.material])) out.changes.push_back({ChangedRegion::Kind::surface, i.entity, i.bounds});
            were.erase(it);
        }
        for (const auto& [id, i] : were) out.changes.push_back({ChangedRegion::Kind::removed, id, i->bounds});
        std::unordered_map<EntityId, const RenderLight*> lit;
        for (const RenderLight& l : old.lights)
            if (l.type != LightType::directional) lit.emplace(l.entity, &l);
        for (const RenderLight& l : out.lights) {
            if (l.type == LightType::directional) continue;
            const auto it = lit.find(l.entity);
            if (it == lit.end()) out.changes.push_back({ChangedRegion::Kind::light, l.entity, light_bounds(l)});
            else {
                if (!(*it->second == l)) out.changes.push_back({ChangedRegion::Kind::light, l.entity, merge(light_bounds(*it->second), light_bounds(l))});
                lit.erase(it);
            }
        }
        for (const auto& [id, l] : lit) out.changes.push_back({ChangedRegion::Kind::light, id, light_bounds(*l)});
        std::ranges::sort(out.changes, {}, [](const ChangedRegion& c) { return std::pair(c.entity, c.kind); });
    }
    last_ = scene;
    return scene;
}

}  // namespace aether::render
