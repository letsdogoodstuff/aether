#include "cloud_map.h"
#include "aether/render/render_scene.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <array>
#include <format>
#include <map>
#include <numbers>
#include <span>
#include <tuple>

#include "aether/animation/player.h"
#include "aether/scene/cloud_cover.h"
#include "atmosphere.h"
#include "posed.h"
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

std::uint64_t new_pose() {
    static std::atomic<std::uint64_t> last = 0;
    return ++last;
}

const RenderFigure* figure_of(const RenderScene* scene, EntityId entity) {
    if (scene == nullptr) return nullptr;
    const auto it = std::ranges::lower_bound(scene->figures, entity, {}, &RenderFigure::entity);
    return it != scene->figures.end() && it->entity == entity ? &*it : nullptr;
}

// How many joints the skin of a mesh can name.
std::size_t joints_of(const Mesh& mesh) { return mesh.joint_bounds().empty() ? 0 : mesh.joint_bounds().back().joint + std::size_t{1}; }

// Whether V of the texture coordinates changes anywhere in the part, so that it can say which way water flows.
bool v_changes(const MeshData& mesh, const MeshPart& part) {
    if (mesh.uvs.empty()) return false;
    const auto of = std::span(mesh.indices).subspan(part.first_index, part.index_count);
    return std::ranges::any_of(of, [&](std::uint32_t i) { return mesh.uvs[i][1] != mesh.uvs[of.front()][1]; });
}

// Of an entity, in the space of the Animator above it. It is the identity for what instantiate() places, up to rounding,
// which is taken away so that parts share their joints.
Mat4 tidy(Mat4 m) {
    const Mat4 unit;
    for (std::size_t i = 0; i < 16; ++i)
        if (std::fabs(m.m[i] - unit.m[i]) > 1e-4f) return m;
    return unit;
}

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

std::vector<Mat4> joints_before(const RenderFigure& figure, const RenderScene& scene, const RenderScene* was) {
    std::vector<Mat4> out = figure.joints;
    const RenderFigure* old = figure_of(was, figure.entity);
    if (old == nullptr || old->pose == figure.pose) return out;
    for (const RenderFigure::Part& p : figure.parts) {
        const auto before = std::ranges::lower_bound(old->parts, p.entity, {}, &RenderFigure::Part::entity);
        if (before == old->parts.end() || before->entity != p.entity || was->meshes[before->mesh] != scene.meshes[p.mesh]) continue;
        std::copy_n(old->joints.begin() + before->first_joint, joints_of(*scene.meshes[p.mesh]), out.begin() + p.first_joint);
    }
    return out;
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
    const auto bent = [](const RenderFigure& f) { return f.joints != f.previous_joints; };
    const auto drifts = [](const RenderMist& m) { return m.look.noise > 0 && m.look.wind != Vec3{}; };
    const auto flows = [](const auto& m) { return m.flow != 0; };
    const bool flies = scene && ((scene->seconds != scene->previous_seconds && (!scene->specks.empty() || std::ranges::any_of(scene->mists, drifts) || std::ranges::any_of(scene->materials, flows))) ||
                                 std::ranges::any_of(scene->mists, moved));
    if (!scene || part >= 1 || (!flies && std::ranges::none_of(scene->instances, moved) && std::ranges::none_of(scene->cameras, moved) && std::ranges::none_of(scene->figures, bent))) return scene;
    auto out = std::make_shared<RenderScene>(*scene);
    part = std::max(part, 0.0f);
    for (RenderInstance& i : out->instances)
        if (moved(i)) i.transform = part_way(i.previous_transform, i.transform, part);
    for (RenderFigure& f : out->figures) {
        if (moved(f)) f.transform = part_way(f.previous_transform, f.transform, part);
        if (!bent(f)) continue;
        for (std::size_t j = 0; j < f.joints.size(); ++j)
            for (std::size_t k = 0; k < 16; ++k) f.joints[j].m[k] = f.previous_joints[j].m[k] + (f.joints[j].m[k] - f.previous_joints[j].m[k]) * part;
        f.pose = new_pose();
    }
    for (RenderCamera& c : out->cameras)
        if (moved(c)) c.transform = part_way(c.previous_transform, c.transform, part);
    out->seconds = scene->previous_seconds + (scene->seconds - scene->previous_seconds) * static_cast<double>(part);
    for (RenderMist& m : out->mists)
        if (moved(m)) m.transform = part_way(m.previous_transform, m.transform, part);
    for (RenderSpecks& s : out->specks)
        if (moved(s)) s.transform = part_way(s.previous_transform, s.transform, part);
    return out;
}

std::shared_ptr<const RenderScene> Extractor::extract(const scene::World& world, std::uint64_t revision, std::uint64_t tick, animation::Player* player, double seconds) {
    auto scene = std::make_shared<RenderScene>();
    RenderScene& out = *scene;
    out.world = world_;
    out.revision = revision;
    out.tick = tick;
    out.seconds = out.previous_seconds = seconds;
    if (last_ && tick < last_->tick) reset();
    if (last_ && tick > last_->tick) {
        before_.clear();
        earlier_ = last_;
        for (const RenderInstance& i : last_->instances) before_.emplace(i.entity, i.transform);
        for (const RenderCamera& c : last_->cameras) before_.emplace(c.entity, c.transform);
    }
    out.previous_seconds = earlier_ ? earlier_->seconds : seconds;
    const auto issue = [&](EntityId entity, std::string message) {
        ++out.issue_count;
        if (out.issues.size() < kMaxIssues) out.issues.push_back({entity, std::move(message)});
    };
    const auto await = [&](const std::string& reference) {
        if (!begun_ && meshes_ != nullptr && meshes_->expects(reference)) asked_.insert(reference);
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
    const auto own_material = [&](EntityId id, const scene::Material& own, bool backdrop) {
        SurfaceMaterial out{.base_color = own.base_color, .opacity = own.opacity, .emissive = scaled_color(own.emissive_color, own.emissive_nits), .roughness = own.roughness,
                            .metallic = own.metallic, .emissive_lights = own.emissive_lights, .double_sided = own.double_sided};
        const auto use = [&](SurfaceMaterial::Slot slot, const std::string& reference) {
            if (reference.empty()) return;
            const auto [known, fresh] = textures.try_emplace(reference);
            if (fresh && meshes_ != nullptr) known->second = meshes_->find_texture(reference);
            if (fresh && !known->second) await(reference);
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
        if (own.unlit || backdrop) {
            const Json::Array* layers = own.layers.as_array();
            if (own.clear_depth > 0 || (layers != nullptr && !layers->empty())) issue(id, backdrop ? "a backdrop is drawn as unlit, so clear_depth and layers have no effect" : "clear_depth and layers have no effect while unlit is on");
            out.set_unlit();
            return out;
        }
        if (own.clear_depth > 0) {
            // Rays cannot know how deep it is where they meet it. This lets most of them through. It casts no shadow, see below.
            SurfaceMaterial water{.base_color = own.base_color, .opacity = 0.3f, .emissive = out.emissive, .roughness = 0.05f, .emissive_lights = own.emissive_lights,
                                  .double_sided = own.double_sided, .clear_depth = own.clear_depth, .wave_height = own.wave_height, .foam = own.foam, .flow = own.flow};
            return water;
        }
        if (own.wave_height > 0 || own.foam > 0 || own.flow != 0) issue(id, "wave_height, foam and flow have no effect while clear_depth is 0");
        if (const Json::Array* a = own.layers.as_array(); a && !a->empty()) {
            std::vector<terrain::GroundLayer> layers;
            for (std::size_t k = 0; k < std::min(a->size(), terrain::kMostLayers); ++k)
                if (auto made = terrain::parse_ground_layer((*a)[k], "layers")) {
                    made->id = static_cast<std::uint32_t>(k);
                    layers.push_back(*made);
                }
            if (own.base_color != scene::Material{}.base_color || !own.base_color_texture.empty() || !own.normal_texture.empty() || !own.metallic_roughness_texture.empty() ||
                !own.emissive_texture.empty() || own.alpha_mode != scene::AlphaMode::opaque || own.metallic != 0)
                issue(id, "a material with layers takes its colours and roughness from them: its base_color, textures, metallic and alpha_mode are not used");
            return SurfaceMaterial{.base_color = {1, 1, 1}, .emissive_lights = own.emissive_lights, .double_sided = own.double_sided, .layers = std::move(layers), .border = own.border};
        }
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

    // Figures: the poses that the player has, the joints that each of their skins has got, and who belongs to which.
    std::span<const animation::Figure> poses;
    if (player != nullptr) {
        player->look(world);
        poses = player->figures();
        for (const animation::Player::Problem& p : player->problems()) issue(p.entity, p.message);
        out.figures.resize(poses.size());
    }
    struct Palette {
        std::uint32_t figure = 0;
        const animation::Rig* rig = nullptr;
        std::uint32_t skin = 0;
        Mat4 extra{};
        std::uint32_t first = 0;
    };
    std::vector<Palette> palettes;
    struct Below {
        std::uint32_t figure = kNoFigure;
        Mat4 place{};       // in the space of the figure
        bool socket = false;  // it is one, or hangs below one, so that the world's own matrix may be older than the pose
    };
    std::unordered_map<EntityId, Below> below;
    std::unordered_map<EntityId, Mat4> sockets;
    if (!poses.empty())
        for (const animation::SocketPlace& s : player->sockets()) sockets.emplace(s.entity, s.place);

    for (const auto& [id, placed] : world.world_transforms()) {
        Mat4 transform = placed;
        Below in;
        if (!poses.empty()) {
            const auto above = below.find(world.parent(id));
            if (above != below.end()) {
                in = above->second;
                if (const auto at = sockets.find(id); at != sockets.end()) {
                    in.place = at->second;
                    in.socket = true;
                } else if (const auto* t = world.get<scene::Transform>(id)) {
                    in.place = in.place * compose(t->position, t->rotation, t->scale);
                }
                if (in.socket) transform = out.figures[in.figure].transform * in.place;
            }
            if (world.get<scene::Animator>(id) != nullptr) {
                // One figure may stand on the hand of another, so its own matrix can be a moved one too.
                const bool moved = in.socket;
                const auto number = static_cast<std::uint32_t>(player->find(id) - poses.data());
                in = {.figure = number, .place = {}, .socket = moved};
                out.figures[number] = {.entity = id, .transform = transform, .previous_transform = transform};
            }
            if (in.figure != kNoFigure) below.emplace(id, in);
        }
        const auto* m = world.get<scene::MeshRenderer>(id);
        std::optional<animation::SkinUse> skin;
        if (m && in.figure != kNoFigure) skin = player->library().skin(m->mesh);
        const animation::Pose* pose = skin ? poses[in.figure].on(skin->rig.get()) : nullptr;
        // What is hidden stays a part of its figure, so that it can come and go without anything being built anew.
        if (m && (m->visible || pose != nullptr)) {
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
                } else {
                    await(m->mesh);
                }
            }
            const Mesh* bent = nullptr;
            std::uint32_t first_joint = 0;
            if (pose != nullptr && known.number != kMissing && joints_of(*out.meshes[known.number]) > 0) {
                const Mesh& mesh = *out.meshes[known.number];
                const animation::Rig::Skin& s = pose->rig->skins()[skin->skin];
                const Mat4 extra = tidy(in.place * skin->to_model);
                RenderFigure& figure = out.figures[in.figure];
                if (joints_of(mesh) > s.joints.size()) {
                    issue(id, "mesh '" + m->mesh.substr(0, 100) + "' names more joints than its skin has, so it does not move");
                } else {
                    auto palette = std::ranges::find_if(palettes, [&](const Palette& p) { return p.figure == in.figure && p.rig == pose->rig.get() && p.skin == skin->skin && p.extra == extra; });
                    if (palette == palettes.end()) {
                        palettes.push_back({in.figure, pose->rig.get(), skin->skin, extra, static_cast<std::uint32_t>(figure.joints.size())});
                        palette = std::prev(palettes.end());
                        const bool plain = extra == Mat4{};
                        for (std::size_t j = 0; j < s.joints.size(); ++j) {
                            const Mat4 bone = pose->joints[s.joints[j]] * s.inverse_bind[j];
                            figure.joints.push_back(plain ? bone : extra * bone);
                        }
                    }
                    bent = &mesh;
                    first_joint = palette->first;
                    figure.parts.push_back({.entity = id, .mesh = known.number, .first_joint = first_joint, .visible = m->visible, .cast_shadows = m->cast_shadows, .camera_visible = m->camera_visible, .light_visible = m->light_visible && !m->backdrop});
                }
            }
            if (!m->visible) {
                // Nothing to draw.
            } else if (known.number == kMissing) {
                issue(id, m->mesh.empty() ? "MeshRenderer.mesh is empty, so nothing is drawn" : "mesh '" + m->mesh.substr(0, 100) + "' is not available, so nothing is drawn");
            } else {
                // A material asset, or else the entity's own, is for the whole mesh. Otherwise each part has the one it came with.
                std::optional<SurfaceMaterial> whole;
                if (!m->material.empty()) {
                    const auto [found, first] = material_assets.try_emplace(m->material);
                    if (first && meshes_ != nullptr) found->second = meshes_->find_material(m->material);
                    if (first && !found->second) await(m->material);
                    whole = found->second;
                    if (!whole) issue(id, "material '" + m->material.substr(0, 100) + "' is not available");
                }
                if (const auto* own = world.get<scene::Material>(id); own && !whole) whole = own_material(id, *own, m->backdrop);
                const Mesh& mesh = *out.meshes[known.number];
                const RenderFigure* figure = bent != nullptr ? &out.figures[in.figure] : nullptr;
                const Mat4& stands = figure != nullptr ? figure->transform : transform;
                Bounds own = mesh.bounds();
                if (figure != nullptr) {
                    own = transform_bounds(figure->joints[first_joint + mesh.joint_bounds().front().joint], mesh.joint_bounds().front().bounds);
                    for (const Mesh::JointBounds& j : mesh.joint_bounds()) own = merge(own, transform_bounds(figure->joints[first_joint + j.joint], j.bounds));
                }
                const Bounds bounds = transform_bounds(stands, own);
                for (std::uint32_t part = 0; part < mesh.data().parts.size(); ++part) {
                    SurfaceMaterial material = whole ? *whole : part < known.materials.size() ? known.materials[part] : SurfaceMaterial{};
                    if (m->backdrop && !material.unlit) {  // of an asset, or none at all
                        material.set_unlit();
                        material.clear_depth = material.wave_height = material.foam = material.flow = 0;
                        material.layers.clear();
                    }
                    if (mesh.vertex_alpha()) read_vertex_alpha(material);
                    if (material.opacity <= 0) continue;  // masked away, or fully transparent
                    if (material.flow != 0 && !v_changes(mesh.data(), mesh.data().parts[part]))
                        issue(id, "V of the mesh's texture coordinates says which way water flows, and is the same all over this mesh: what is level stays still");
                    if (!material_numbers.contains(material)) {  // once for all that share it
                        if (material.wants_second_uvs) issue(id, "a texture is made for the mesh's second set of UVs, which is not supported yet; it is drawn with the first");
                        if (!material.exact_for_rays()) issue(id, "the textures are placed differently (KHR_texture_transform); GI, reflections and shadows of this surface place all as the first");
                    }
                    out.instances.push_back({.entity = id, .mesh = known.number, .part = part, .material = number_of(material), .cast_shadows = m->cast_shadows && !material.water(), .camera_visible = m->camera_visible, .light_visible = m->light_visible && !m->backdrop, .backdrop = m->backdrop,
                                             .figure = figure != nullptr ? in.figure : kNoFigure, .transform = stands, .previous_transform = earlier(id, stands), .bounds = bounds});
                }
            }
        }
        if (world.get<scene::Terrain>(id) != nullptr && meshes_ != nullptr) {
            Mat4 place;
            for (std::size_t i = 12; i < 15; ++i) place.m[i] = transform.m[i];
            for (TerrainMesh& piece : meshes_->terrain(world, id)) {
                const auto number = static_cast<std::uint32_t>(out.meshes.size());
                out.meshes.push_back(std::move(piece.mesh));
                const Mesh& mesh = *out.meshes.back();
                const Bounds bounds = transform_bounds(place, mesh.bounds());
                for (std::uint32_t part = 0; part < mesh.data().parts.size() && part < piece.materials.size(); ++part)
                    out.instances.push_back({.entity = id, .mesh = number, .part = part, .material = number_of(piece.materials[part]), .piece = piece.piece + 1,
                                             .transform = place, .previous_transform = earlier(id, place), .bounds = bounds});
            }
        }
        if (const auto* c = world.get<scene::Camera>(id)) {
            const Mat4 frame = rigid(transform);
            out.cameras.push_back({.entity = id, .transform = frame, .previous_transform = earlier(id, frame),
                                   .orthographic = c->projection == scene::Projection::orthographic, .fov_y = c->fov_y, .ortho_height = c->ortho_height,
                                   .near_plane = c->near_plane, .far_plane = c->far_plane, .ev100 = c->manual_exposure ? std::optional(c->exposure_ev100) : std::nullopt, .night_darkness = c->night_darkness, .active = c->active});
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
        const auto throws = [&](const std::string& reference) -> SurfaceTexture {
            if (reference.empty()) return {};
            const auto [known, fresh] = textures.try_emplace(reference);
            if (fresh && meshes_ != nullptr) known->second = meshes_->find_texture(reference);
            if (fresh && !known->second) await(reference);
            if (!known->second) issue(id, "texture '" + reference.substr(0, 100) + "' is not available, so the lamp shines without its pattern");
            else if (!texture_models.contains(known->second.model)) texture_models.emplace(known->second.model, meshes_->find_model(known->second.model));
            return known->second;
        };
        if (const auto* d = world.get<scene::DirectionalLight>(id)) {
            RenderLight l = light(LightType::directional);
            l.color = d->color;
            l.intensity = d->lux;
            l.radius = d->angular_diameter / 2;
            l.cast_shadows = d->cast_shadows;
            l.shade_strength = std::clamp(d->cloud_shadow_strength, 0.0f, 1.0f);
            l.shade_size = std::max(d->cloud_shadow_size, 1.0f);
            if (l.intensity > 0) directional.push_back(l);
        }
        if (const auto* p = world.get<scene::PointLight>(id)) {
            RenderLight l = light(LightType::point);
            l.color = p->color;
            l.intensity = p->lumens / (4 * kPi);
            l.range = p->range;
            l.radius = p->source_radius;
            l.cast_shadows = p->cast_shadows;
            l.pattern = throws(p->pattern);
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
            l.pattern = throws(s->pattern);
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
            else out.fog = RenderFog{.color = f->color, .extinction = f->density * 3912 / f->visual_range, .falloff = f->falloff / 1000, .base = transform_point(transform, {}).y / 1000, .start = f->start / 1000};
        }
        if (const auto* f = world.get<scene::FogVolume>(id)) out.mists.push_back({.entity = id, .transform = transform, .previous_transform = transform, .look = *f});
        if (const auto* p = world.get<scene::Particles>(id); p != nullptr && p->rate > 0) {
            const Mat4 frame = rigid(transform);
            out.specks.push_back({.entity = id, .transform = frame, .previous_transform = frame, .look = *p});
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

    // Figures with nothing that bends are none to the renderer.
    std::vector<std::uint32_t> numbers(out.figures.size(), kNoFigure);
    std::uint32_t kept = 0;
    for (std::uint32_t f = 0; f < out.figures.size(); ++f) {
        if (out.figures[f].parts.empty()) continue;
        numbers[f] = kept;
        if (kept != f) out.figures[kept] = std::move(out.figures[f]);
        ++kept;
    }
    out.figures.resize(kept);
    for (RenderInstance& i : out.instances)
        if (i.figure != kNoFigure) i.figure = numbers[i.figure];
    for (RenderFigure& f : out.figures) {
        std::ranges::sort(f.parts, {}, &RenderFigure::Part::entity);
        f.previous_joints = joints_before(f, out, earlier_.get());
        if (const RenderFigure* was = figure_of(earlier_.get(), f.entity)) f.previous_transform = was->transform;
        const RenderFigure* last = figure_of(last_.get(), f.entity);
        const auto same = [&](const RenderFigure::Part& a, const RenderFigure::Part& b) {
            return a.entity == b.entity && a.first_joint == b.first_joint && a.visible == b.visible && a.cast_shadows == b.cast_shadows && a.camera_visible == b.camera_visible && a.light_visible == b.light_visible && out.meshes[a.mesh] == last_->meshes[b.mesh];
        };
        f.pose = last != nullptr && last->joints == f.joints && std::ranges::equal(f.parts, last->parts, same) ? last->pose : new_pose();
    }

    // Draws are grouped by part.
    std::ranges::sort(out.instances, {}, [](const RenderInstance& i) { return std::tuple(i.mesh, i.part, i.entity); });
    // Cloud shadows take as much of the sky as the clouds of the SkyLight cover.
    const float covered = std::clamp((sky ? *sky : scene::SkyLight{}).cloud_cover, 0.0f, 1.0f);
    for (RenderLight& l : directional) {
        if (l.shade_strength <= 0 || covered <= 0) continue;
        l.shade_cover = covered;
        l.pattern = {kCloudMap, 0};
        texture_models.try_emplace(kCloudMap, cloud_map());
    }
    for (auto& [handle, content] : texture_models) out.textures.push_back({handle, std::move(content)});
    std::ranges::sort(out.cameras, {}, &RenderCamera::entity);
    std::ranges::sort(out.mists, {}, &RenderMist::entity);
    for (RenderMist& m : out.mists) {
        if (!earlier_) break;
        const auto was = std::ranges::lower_bound(earlier_->mists, m.entity, {}, &RenderMist::entity);
        if (was != earlier_->mists.end() && was->entity == m.entity) m.previous_transform = was->transform;
    }
    std::ranges::sort(out.specks, {}, &RenderSpecks::entity);
    float room = kMaxSpecks;
    for (RenderSpecks& s : out.specks) {
        const float wanted = s.look.rate * s.look.lifetime, given = std::min(wanted, room);
        room -= given;
        if (given < wanted) {
            issue(s.entity, std::format("only {:.0f} of its {:.0f} Particles are shown, because a scene has at most {} at once", given, wanted, kMaxSpecks));
            s.look.rate = given / s.look.lifetime;
        }
        if (!earlier_) continue;
        const auto was = std::ranges::lower_bound(earlier_->specks, s.entity, {}, &RenderSpecks::entity);
        if (was != earlier_->specks.end() && was->entity == s.entity) s.previous_transform = was->transform;
    }
    std::erase_if(out.specks, [](const RenderSpecks& s) { return s.look.rate <= 0; });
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
        const scene::SkyLight air = sky ? *sky : scene::SkyLight{};
        out.sky.haze = atmosphere::haze_of(air.visual_range);
        out.sky.clouds = scene::cloud_level(air.cloud_cover);
        out.sky.diffuse = std::max(air.diffuse, 0.0f);
        const atmosphere::Sunlight light = atmosphere::sunlight(sine, sun.radius, out.sky.haze);
        const Vec3 lux = sun.color * sun.intensity;
        out.sky.above_air = lux * (1 / atmosphere::overhead(out.sky.haze));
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
        std::map<std::tuple<EntityId, std::uint32_t, std::uint32_t>, const RenderInstance*> were;
        for (const RenderInstance& i : old.instances)
            if (i.light_visible) were.emplace(std::tuple(i.entity, i.part, i.piece), &i);
        for (const RenderInstance& i : out.instances) {
            if (!i.light_visible) continue;  // no light meets it
            const auto it = were.find({i.entity, i.part, i.piece});
            if (it == were.end()) {
                out.changes.push_back({ChangedRegion::Kind::added, i.entity, i.bounds});
                continue;
            }
            const RenderInstance& o = *it->second;
            const auto pose_of = [](const RenderScene& s, const RenderInstance& x) { return x.figure == kNoFigure ? 0 : s.figures[x.figure].pose; };
            if (!(o.transform == i.transform) || pose_of(old, o) != pose_of(out, i) || old.meshes[o.mesh] != out.meshes[i.mesh] || o.cast_shadows != i.cast_shadows)
                out.changes.push_back({ChangedRegion::Kind::moved, i.entity, merge(o.bounds, i.bounds)});
            else if (!(old.materials[o.material] == out.materials[i.material])) out.changes.push_back({ChangedRegion::Kind::surface, i.entity, i.bounds});
            were.erase(it);
        }
        for (const auto& [key, i] : were) out.changes.push_back({ChangedRegion::Kind::removed, std::get<0>(key), i->bounds});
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
    // What a world names later may take its time without anybody waiting for it.
    begun_ = true;
    std::erase_if(asked_, [&](const std::string& reference) { return !meshes_->expects(reference); });
    out.awaits = !asked_.empty();
    last_ = scene;
    return scene;
}

}  // namespace aether::render
