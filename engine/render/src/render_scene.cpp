#include "aether/render/render_scene.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <array>
#include <map>
#include <numbers>
#include <tuple>

#include "atmosphere.h"
#include "surface.h"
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

std::uint64_t new_world() {
    static std::atomic<std::uint64_t> last = 0;
    return ++last;
}

namespace {
// Good for the small turns of one tick: each axis goes straight and keeps its length.
Mat4 part_way(const Mat4& from, const Mat4& to, float part) {
    Mat4 out = to;
    for (std::size_t c = 0; c < 4; ++c) {
        float was = 0, is = 0, got = 0;
        for (std::size_t r = 0; r < 3; ++r) {
            const float a = from.m[c * 4 + r], b = to.m[c * 4 + r], v = a + (b - a) * part;
            out.m[c * 4 + r] = v;
            was += a * a;
            is += b * b;
            got += v * v;
        }
        if (c == 3 || got <= 1e-12f) continue;
        const float scale = (std::sqrt(was) + (std::sqrt(is) - std::sqrt(was)) * part) / std::sqrt(got);
        for (std::size_t r = 0; r < 3; ++r) out.m[c * 4 + r] *= scale;
    }
    return out;
}
}  // namespace

std::shared_ptr<const RenderScene> between(const std::shared_ptr<const RenderScene>& scene, float part) {
    // What jumped further than anything travels in a tick was put there, and is not shown on the way.
    const auto moved = [](const auto& x) {
        const Mat4 &a = x.transform, &b = x.previous_transform;
        const float dx = a.m[12] - b.m[12], dy = a.m[13] - b.m[13], dz = a.m[14] - b.m[14];
        return !(a == b) && dx * dx + dy * dy + dz * dz <= 100.0f;
    };
    if (!scene || part >= 1 || (std::ranges::none_of(scene->instances, moved) && std::ranges::none_of(scene->cameras, moved))) return scene;
    auto out = std::make_shared<RenderScene>(*scene);
    part = std::max(part, 0.0f);
    for (RenderInstance& i : out->instances)
        if (moved(i)) i.transform = part_way(i.previous_transform, i.transform, part);
    for (RenderCamera& c : out->cameras)
        if (moved(c)) c.transform = part_way(c.previous_transform, c.transform, part);
    return out;
}

std::shared_ptr<const RenderScene> Extractor::extract(const scene::World& world, std::uint64_t revision, std::uint64_t tick) {
    auto scene = std::make_shared<RenderScene>();
    RenderScene& out = *scene;
    out.world = world_;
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

    constexpr std::uint32_t kMissing = ~0u;
    struct Known {
        std::uint32_t number = kMissing;  // of the mesh
        std::vector<SurfaceMaterial> materials;  // of its parts, or none
    };
    std::unordered_map<std::string, Known> meshes;  // by reference
    std::unordered_map<std::string, std::optional<SurfaceMaterial>> material_assets;  // by reference
    std::unordered_map<std::string, SurfaceTexture> textures;                // by reference
    std::unordered_map<SurfaceMaterial, std::uint32_t, SurfaceMaterialHash> material_numbers;
    std::map<std::uint64_t, std::shared_ptr<const assets::Model>> texture_models;
    const auto own_material = [&](EntityId id, const scene::Material& own) {
        SurfaceMaterial out{.base_color = own.base_color, .opacity = own.opacity, .emissive = scaled_color(own.emissive_color, own.emissive_nits), .roughness = own.roughness,
                            .metallic = own.metallic, .emissive_lights = own.emissive_lights, .double_sided = own.double_sided};
        const auto use = [&](SurfaceMaterial::Slot slot, const std::string& reference) {
            if (reference.empty()) return;
            const auto [known, fresh] = textures.try_emplace(reference);
            if (fresh && meshes_ != nullptr) known->second = meshes_->find_texture(reference);
            out.textures[slot] = known->second;
            if (reference == kTiles) issue(id, "asset:tiles works as base_color_texture only, so the material's constant is shown here");
            else if (!known->second) issue(id, "texture '" + reference.substr(0, 100) + "' is not available, so the material's constant is shown");
        };
        if (own.base_color_texture == kTiles) out.tiles = true;
        else use(SurfaceMaterial::base, own.base_color_texture);
        use(SurfaceMaterial::surface, own.metallic_roughness_texture);
        use(SurfaceMaterial::normal, own.normal_texture);
        use(SurfaceMaterial::light, own.emissive_texture);
        if (own.alpha_mode == scene::AlphaMode::opaque && own.opacity < 1) issue(id, "opacity has no effect while alpha_mode is opaque; use blend or mask");
        set_alpha(out, own.alpha_mode, own.alpha_cutoff);
        return out;
    };
    const auto number_of = [&](const SurfaceMaterial& material) {
        const auto [slot, fresh] = material_numbers.try_emplace(material, static_cast<std::uint32_t>(out.materials.size()));
        if (fresh) {
            out.materials.push_back(material);
            for (const SurfaceTexture& t : material.textures)
                if (t && !texture_models.contains(t.model)) texture_models.emplace(t.model, meshes_->find_model(t.model));
        }
        return slot->second;
    };
    const RenderLight* brightest = nullptr;
    std::vector<RenderLight> directional, local;
    std::optional<scene::SkyLight> sky;
    EntityId sky_entity{};

    for (const auto& [id, transform] : world.world_transforms()) {
        if (const auto* m = world.get<scene::MeshRenderer>(id); m && m->visible) {
            auto [slot, fresh] = meshes.try_emplace(m->mesh);
            Known& known = slot->second;
            if (fresh) {
                auto mesh = builtin_mesh(m->mesh);
                if (!mesh && meshes_ != nullptr) {
                    mesh = meshes_->find_mesh(m->mesh);
                    if (mesh) known.materials = meshes_->materials_of(m->mesh);
                }
                if (mesh) {
                    known.number = static_cast<std::uint32_t>(out.meshes.size());
                    out.meshes.push_back(std::move(mesh));
                }
            }
            if (known.number == kMissing) {
                issue(id, m->mesh.empty() ? "MeshRenderer.mesh is empty, so nothing is drawn" : "mesh '" + m->mesh.substr(0, 100) + "' is not available, so nothing is drawn");
            } else {
                // A material asset, or else the entity's own, is for the whole mesh. Otherwise each part has the one it came with.
                std::optional<SurfaceMaterial> whole;
                if (!m->material.empty()) {
                    const auto [found, first] = material_assets.try_emplace(m->material);
                    if (first && meshes_ != nullptr) found->second = meshes_->find_material(m->material);
                    whole = found->second;
                    if (!whole) issue(id, "material '" + m->material.substr(0, 100) + "' is not available");
                }
                if (const auto* own = world.get<scene::Material>(id); own && !whole) whole = own_material(id, *own);
                const Mesh& mesh = *out.meshes[known.number];
                const Bounds bounds = transform_bounds(transform, mesh.bounds());
                for (std::uint32_t part = 0; part < mesh.data().parts.size(); ++part) {
                    const SurfaceMaterial material = whole ? *whole : part < known.materials.size() ? known.materials[part] : SurfaceMaterial{};
                    if (material.opacity <= 0) continue;  // masked away, or fully transparent
                    if (!material_numbers.contains(material)) {  // once for all that share it
                        if (material.wants_second_uvs) issue(id, "a texture is made for the mesh's second set of UVs, which is not supported yet; it is drawn with the first");
                        if (!material.exact_for_rays()) issue(id, "the textures are placed differently (KHR_texture_transform); GI, reflections and shadows of this surface place all as the first");
                    }
                    out.instances.push_back({.entity = id, .mesh = known.number, .part = part, .material = number_of(material), .cast_shadows = m->cast_shadows, .camera_visible = m->camera_visible,
                                             .transform = transform, .previous_transform = earlier(id, transform), .bounds = bounds});
                }
            }
        }
        if (const auto* c = world.get<scene::Camera>(id)) {
            const Mat4 frame = rigid(transform);
            out.cameras.push_back({.entity = id, .transform = frame, .previous_transform = earlier(id, frame),
                                   .orthographic = c->projection == scene::Projection::orthographic, .fov_y = c->fov_y, .ortho_height = c->ortho_height,
                                   .near_plane = c->near_plane, .far_plane = c->far_plane, .ev100 = c->manual_exposure ? std::optional(c->exposure_ev100) : std::nullopt, .active = c->active});
            if (!c->manual_exposure && c->exposure_ev100 != scene::Camera{}.exposure_ev100) issue(id, "exposure_ev100 has no effect while manual_exposure is false");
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
        if (const auto* f = world.get<scene::HeightFog>(id)) {
            // Koschmieder: 2 % of the contrast is left after an optical depth of 3.912.
            if (out.fog) issue(id, "there is already a HeightFog; this one is ignored");
            else out.fog = RenderFog{.color = f->color, .extinction = 3912 / f->visual_range, .falloff = f->falloff / 1000, .base = transform_point(transform, {}).y / 1000, .start = f->start / 1000};
        }
        if (const auto* s = world.get<scene::SkyLight>(id)) {
            if (sky) issue(id, "there is already a SkyLight; this one is ignored");
            else {
                sky = *s;
                sky_entity = id;
                if (!s->environment.empty()) issue(id, "environment maps are not supported yet; the sky is shown as it is without one");
            }
        }
    }

    // Draws are grouped by part.
    std::ranges::sort(out.instances, {}, [](const RenderInstance& i) { return std::tuple(i.mesh, i.part, i.entity); });
    for (auto& [handle, content] : texture_models) out.textures.push_back({handle, std::move(content)});
    std::ranges::sort(out.cameras, {}, &RenderCamera::entity);
    std::ranges::sort(directional, {}, [](const RenderLight& l) { return std::pair(-l.intensity * luminance(l.color), l.entity); });
    std::ranges::sort(local, {}, &RenderLight::entity);
    out.lights = std::move(directional);
    out.lights.insert(out.lights.end(), local.begin(), local.end());
    brightest = out.sun();

    if (sky) {
        const bool lit = sky->intensity > 0 && luminance(sky->color) > 0, uniform = sky->nits > 0;
        if (lit && !uniform && brightest == nullptr)
            issue(sky_entity, "this SkyLight gives no light: with nits 0 it shows the sky that a DirectionalLight makes, and there is none. Add a DirectionalLight, or set nits for a uniform sky");
        out.sky.kind = !lit ? RenderSky::Kind::none : uniform ? RenderSky::Kind::uniform : brightest != nullptr ? RenderSky::Kind::atmosphere : RenderSky::Kind::none;
        out.sky.color = sky->color * sky->intensity;
        out.sky.nits = sky->nits;
    } else if (brightest != nullptr) {
        out.sky.kind = RenderSky::Kind::atmosphere;
    }
    if (out.sky.kind == RenderSky::Kind::atmosphere) {
        // The authored colour is that above the air, and the authored lux are what a white sun brings to the ground from
        // overhead. Without a computed atmosphere the light is taken as it is.
        RenderLight& sun = out.lights.front();
        const float sine = -sun.direction.y;
        const atmosphere::Sunlight light = atmosphere::sunlight(sine, sun.radius);
        const Vec3 lux = sun.color * sun.intensity;
        out.sky.above_air = lux * (1 / atmosphere::overhead());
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
        std::map<std::pair<EntityId, std::uint32_t>, const RenderInstance*> were;
        for (const RenderInstance& i : old.instances) were.emplace(std::pair(i.entity, i.part), &i);
        for (const RenderInstance& i : out.instances) {
            const auto it = were.find({i.entity, i.part});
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
        for (const auto& [key, i] : were) out.changes.push_back({ChangedRegion::Kind::removed, key.first, i->bounds});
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
