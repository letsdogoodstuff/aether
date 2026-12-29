#include "ray_scene.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <set>

#include "aether/assets/types.h"

namespace aether::render {
using namespace radiance;
namespace {
constexpr std::uint64_t kWater = std::uint64_t{1} << 61;  // in RtInstance::id, beside the number of the entity: its level water
constexpr std::uint64_t kTerrain = std::uint64_t{1} << 60;  // one piece of one
}

Result<RayScene> RayScene::create(rhi::Device& device) {
    auto rt = RtScene::create(device);
    if (!rt) return fail(std::move(rt.error()));
    RayScene out;
    out.rt_ = std::make_unique<RtScene>(std::move(*rt));
    return out;
}

void RayScene::set_sky(RtSky::Kind kind, Vec3 nits, std::uint32_t width, std::uint32_t height, std::vector<std::array<float, 4>> texels, float diffuse) {
    if (sky_.handle) scene_ = nullptr;  // its tables name a texture that may go now
    texels_ = std::move(texels);
    sky_ = {.kind = kind, .radiance = nits, .diffuse = diffuse, .version = sky_.version + 1, .width = width, .height = height, .texels = texels_};
}

void RayScene::set_sky(rhi::TextureHandle panorama, std::uint32_t width, std::uint32_t height, float diffuse) {
    if (sky_.handle && sky_.handle != panorama) scene_ = nullptr;
    texels_.clear();
    sky_ = {.kind = RtSky::Kind::panorama, .diffuse = diffuse, .version = sky_.version + 1, .width = width, .height = height, .handle = panorama};
}

void RayScene::set_ahead(std::vector<std::shared_ptr<const Mesh>> meshes) {
    if (meshes == ahead_) return;
    ahead_ = std::move(meshes);
    scene_ = nullptr;
}

void RayScene::set_textures(Textures textures) {
    textures_ = std::move(textures);
    texture_list_.clear();
    std::set<std::uint64_t> listed;  // models that use the same picture share one texture
    for (const auto& [key, texture] : textures_) {
        if (listed.insert(texture.id).second) texture_list_.push_back(texture);
    }
    scene_ = nullptr;  // materials name them
}

namespace {

// What rays see of ground: of each layer the tone between its two, without the fine pattern, and of the weights the two
// heaviest, sharpened by a smooth step as broad as the noise makes a border.
struct GroundMean {
    Vec3 color{};
    Vec3 emissive{};
    float roughness = 0;
};
GroundMean mean_of(const std::vector<terrain::GroundLayer>& layers, float border, const std::array<std::uint8_t, 8>& w) {
    std::size_t first = 0, second = 0;
    float a = w[0] / 255.0f, c = 0;
    for (std::size_t k = 1; k < layers.size(); ++k) {
        const float one = w[k] / 255.0f;
        if (one > a) c = a, second = first, a = one, first = k;
        else if (one > c) c = one, second = k;
    }
    float share = 0;
    if (c > 0.02f) {
        const float width = 0.05f + 0.35f * border, t = std::clamp((c - a) / (2 * width) + 0.5f, 0.0f, 1.0f);
        share = t * t * (3 - 2 * t);
    }
    GroundMean out;
    for (const auto& [layer, part] : {std::pair{first, 1 - share}, std::pair{second, share}}) {
        const terrain::GroundLayer& l = layers[layer];
        // The middle of the two tones, leaning to the second by as much as the patches brighten where that tone is (computed
        // from the noise: 0.053 with its broad patches, 0.019 with the tufts that only unbanded ground has).
        const float lean = 0.5f + l.patches * (0.053f + 0.019f * (1 - l.strata));
        out.color.x += part * std::lerp(l.color[0], l.second[0], lean);
        out.color.y += part * std::lerp(l.color[1], l.second[1], lean);
        out.color.z += part * std::lerp(l.color[2], l.second[2], lean);
        out.emissive = {out.emissive.x + part * l.emissive[0], out.emissive.y + part * l.emissive[1], out.emissive.z + part * l.emissive[2]};
        out.roughness += part * l.roughness;
    }
    return out;
}

}  // namespace

// The ground of one part of a mesh, as vertex colours and one material for rays. Kept while the scene shows it.
const RayScene::Ground& RayScene::ground(const Mesh& mesh, std::size_t part, const SurfaceMaterial& m) {
    std::uint64_t key = SurfaceMaterialHash{}(m);
    key = key * 1099511628211u + mesh.id();
    key = key * 1099511628211u + part;
    const auto [at, fresh] = grounds_.try_emplace(key);
    Ground& out = at->second;
    out.used = true;
    if (!fresh) return out;
    out.key = key;
    const MeshData& d = mesh.data();
    out.colors = d.colors;
    if (out.colors.empty()) out.colors.assign(d.positions.size(), {1, 1, 1, 1});
    std::vector<bool> done(d.positions.size());
    double roughness = 0, lit[3]{}, count = 0;  // of many vertices, more than a float adds up well
    for (const std::uint32_t v : std::span(d.indices).subspan(d.parts[part].first_index, d.parts[part].index_count)) {
        if (done[v]) continue;
        done[v] = true;
        const GroundMean mean = mean_of(m.layers, m.border, d.layer_weights.empty() ? std::array<std::uint8_t, 8>{} : d.layer_weights[v]);
        out.colors[v] = {out.colors[v][0] * mean.color.x, out.colors[v][1] * mean.color.y, out.colors[v][2] * mean.color.z, 1};
        roughness += static_cast<double>(mean.roughness), lit[0] += static_cast<double>(mean.emissive.x), lit[1] += static_cast<double>(mean.emissive.y), lit[2] += static_cast<double>(mean.emissive.z), ++count;
    }
    out.roughness = static_cast<float>(roughness / std::max(count, 1.0));
    // What glows is spread evenly over the mesh for rays: the same light in all, from a wider place.
    out.emissive = {static_cast<float>(lit[0] / std::max(count, 1.0)), static_cast<float>(lit[1] / std::max(count, 1.0)), static_cast<float>(lit[2] / std::max(count, 1.0))};
    return out;
}

Vec3 ray_base_color(const RenderScene& scene, const SurfaceMaterial& material, bool resident) {
    const Vec3 factor = material.base_color;
    const auto& base = material.textures[SurfaceMaterial::base];
    // A dark tint can hide even a large gain. Honour the explicit flag and
    // keep the high-factor fallback for older hosts that never supplied it.
    if (resident || !base || (!material.ray_base_average && std::max({factor.x, factor.y, factor.z}) <= 1)) return factor;

    // Only read a complete average that is already in memory. Do not request
    // pixels, unpack block compression or change ordinary material defaults.
    const auto at = std::ranges::lower_bound(scene.textures, base.model, {}, &TextureModel::handle);
    if (at == scene.textures.end() || at->handle != base.model || !at->content || base.index >= at->content->textures.size()) return factor;
    const auto& texture = at->content->textures[base.index];
    if (texture.format != assets::TextureFormat::rgba8 || texture.mips.empty()) return factor;
    const auto& mip = texture.mips.back();
    if (mip.width != 1 || mip.height != 1 || mip.bytes.size() != 4) return factor;
    const auto linear = [&](std::uint8_t byte) {
        const float c = static_cast<float>(byte) / 255;
        if (!texture.srgb) return c;
        return c <= .04045f ? c / 12.92f : std::pow((c + .055f) / 1.055f, 2.4f);
    };
    return {factor.x * linear(mip.bytes[0]), factor.y * linear(mip.bytes[1]), factor.z * linear(mip.bytes[2])};
}

// Both sides use metres, counter-clockwise front faces, perceptual roughness, nits, and RenderLight's units. A dielectric
// reflects 4% head-on, which is `specular` 1 there. Rays see neither normal nor occlusion textures.
void RayScene::convert(const RenderScene& s, const Posed& posed, std::size_t max_lights) {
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
            const auto base = texture(m.textures[SurfaceMaterial::base]);
            RtMaterial out{.id = slot->second, .base_color = ray_base_color(s, m, base != 0), .opacity = m.opacity, .emissive = m.emissive, .emissive_lights = m.emissive_lights, .roughness = m.roughness, .metallic = m.metallic,
                           .alpha_cutoff = m.alpha_cutoff, .reads_alpha = m.reads_alpha, .base_color_texture = base, .surface_texture = texture(m.textures[SurfaceMaterial::surface]),
                           .emissive_texture = texture(m.textures[SurfaceMaterial::light]), .emissive_texture_mean = m.emissive_texture_mean, .uv_transform = m.uv_transform_for_rays(), .emission_tint = m.ray_emission_tint};
            // This material goes to the ray scene only. The host and the raster
            // pass keep the original emission, even if this surface casts no light.
            if (spill_ != 1 && out.emissive_lights) {
                const auto e = out.emissive;
                out.emissive = {e.x * spill_, e.y * spill_, e.z * spill_};
            }
            // Level water, see `level_water` below. It reflects 2 % head-on.
            if (m.water() && m.opacity > 0.5f) out.clear_depth = m.clear_depth, out.specular = 0.5f;
            // There, a surface of full opacity without a cutoff does not look at its texture's alpha.
            if (m.reads_alpha && m.alpha_cutoff < 0 && (out.base_color_texture != 0 || !m.textures[SurfaceMaterial::base])) out.opacity = std::min(m.opacity, 0.9999f);
            materials_.push_back(out);
        }
        return slot->second;
    };
    // Ground that is not traced by its vertices, as that of figures, has the middle of all its layers.
    const auto flattened = [](SurfaceMaterial m) {
        Vec3 sum{};
        float rough = 0;
        for (const terrain::GroundLayer& l : m.layers) {
            sum = {sum.x + (l.color[0] + l.second[0]) / 2, sum.y + (l.color[1] + l.second[1]) / 2, sum.z + (l.color[2] + l.second[2]) / 2};
            rough += l.roughness;
        }
        const float n = static_cast<float>(m.layers.size());
        m.base_color = {sum.x / n, sum.y / n, sum.z / n};
        m.roughness = rough / n;
        m.layers.clear();
        return m;
    };
    for (const SurfaceMaterial& m : s.materials) material_of_.push_back(add(m.layers.empty() ? m : flattened(m)));
    for (auto& [key, one] : grounds_) one.used = false;

    // One instance per entity, with a material for each part of its mesh. A part that is not drawn lets every ray through.
    // Level water is an instance of its own, since only rays that ask for water meet it. Water that glows, and that of figures, is not:
    // it stops the share of the rays that its opacity says, however deep it is.
    struct Whole { const RenderInstance* first; std::uint64_t id; bool see_through; std::vector<std::uint64_t> materials; std::vector<std::array<float, 4>> colors; std::vector<const Ground*> grounds{}; };
    falls_.find(s);
    std::vector<Whole> wholes;
    std::unordered_map<std::uint64_t, std::size_t> numbers;  // by id
    // Each piece of a terrain is an instance of its own, since it has a mesh of its own.
    const auto number_of = [](const RenderInstance& i) {
        return i.piece == 0 ? i.entity.value : kTerrain | (i.entity.value & ((std::uint64_t{1} << 40) - 1)) << 20 | (i.piece - 1);
    };
    const auto whole_of = [&](const RenderInstance& i, bool water) -> Whole& {
        const std::uint64_t id = number_of(i) | (water ? kWater : 0);
        const auto [slot, fresh] = numbers.try_emplace(id, wholes.size());
        if (fresh) wholes.push_back({&i, id, false, std::vector<std::uint64_t>(s.meshes[i.mesh]->data().parts.size()), {}});
        return wholes[slot->second];
    };
    const auto level_water = [&](SurfaceMaterial m, bool by_vertex) {
        m.opacity = by_vertex ? 0.9999f : 1.0f;  // at 1 rays would not ask the vertices
        if (by_vertex) m.base_color = {1, 1, 1};
        return add(m);
    };
    for (const RenderInstance& i : s.instances) {
        if (i.figure != kNoFigure || !i.light_visible) continue;
        const SurfaceMaterial& material = s.materials[i.material];
        const std::span<const Foot> feet = falls_.feet(s, i);
        const bool water = material.water() && material.emissive == Vec3{};
        if (!feet.empty()) {
            const MeshData& d = s.meshes[i.mesh]->data();
            std::vector<std::array<float, 4>> sheet = d.colors, level;
            if (sheet.empty()) sheet.assign(d.positions.size(), {1, 1, 1, 1});
            // Parts share the colours of their mesh, so those that were there before keep theirs.
            const auto known = numbers.find(number_of(i)), known_level = numbers.find(number_of(i) | kWater);
            if (known != numbers.end() && !wholes[known->second].colors.empty()) sheet = wholes[known->second].colors;
            level = known_level != numbers.end() && !wholes[known_level->second].colors.empty() ? wholes[known_level->second].colors : sheet;
            mean_colors(d, d.parts[i.part], i.transform, feet, material, sheet, level);
            if (!water) {  // the level stretches as well, at the opacity of the material: each vertex once, although triangles share them
                std::vector<bool> done(sheet.size());
                for (const std::uint32_t v : std::span(d.indices).subspan(d.parts[i.part].first_index, d.parts[i.part].index_count)) {
                    if (done[v]) continue;
                    done[v] = true;
                    const float flat = level[v][3] * material.opacity, stops = sheet[v][3] + flat;
                    for (std::size_t k = 0; k < 3; ++k) sheet[v][k] = (sheet[v][k] * sheet[v][3] + level[v][k] * flat) / std::max(stops, 1e-3f);
                    sheet[v][3] = stops;
                }
            }
            SurfaceMaterial by_vertex = material;
            by_vertex.base_color = {1, 1, 1};
            by_vertex.opacity = 0.9999f;
            by_vertex.clear_depth = 0;
            Whole& falling = whole_of(i, false);
            falling.colors = std::move(sheet);
            falling.materials[i.part] = add(by_vertex);
            falling.see_through = true;
            if (!water) continue;
            Whole& w = whole_of(i, true);
            w.colors = std::move(level);
            w.materials[i.part] = level_water(material, true);
            w.see_through = true;
            continue;
        }
        if (!material.layers.empty()) {
            // Rays see ground by the colours of its vertices.
            const Ground& g = ground(*s.meshes[i.mesh], i.part, material);
            SurfaceMaterial plain = material;
            plain.layers.clear();
            plain.base_color = {1, 1, 1};
            plain.roughness = g.roughness;
            plain.emissive = g.emissive;
            Whole& w = whole_of(i, false);
            w.materials[i.part] = add(plain);
            w.grounds.push_back(&g);
            continue;
        }
        Whole& w = whole_of(i, water);
        w.materials[i.part] = water ? level_water(material, false) : material_of_[i.material];
        w.see_through |= !water && material.see_through();
    }
    for (auto& [id, sheet] : sheets_) sheet.used = false;
    std::erase_if(grounds_, [](const auto& one) { return !one.second.used; });
    for (Whole& w : wholes) {
        if (!w.grounds.empty()) {
            std::uint64_t key = 0;
            for (const Ground* g : w.grounds) key = key * 1099511628211u + g->key;
            Sheet& sheet = sheets_[w.id];
            sheet.used = true;
            if (sheet.ground == key && sheet.mesh == s.meshes[w.first->mesh]->id()) continue;
            sheet.ground = key;
            sheet.mesh = s.meshes[w.first->mesh]->id();
            sheet.colors = w.grounds.front()->colors;
            const MeshData& d = s.meshes[w.first->mesh]->data();
            // Parts share the colours of their mesh: each takes those of its own vertices.
            for (std::size_t k = 1; k < w.grounds.size(); ++k)
                for (std::size_t v = 0; v < sheet.colors.size(); ++v)
                    if (const auto& c = w.grounds[k]->colors[v]; !d.colors.empty() ? c != d.colors[v] : c != std::array<float, 4>{1, 1, 1, 1}) sheet.colors[v] = c;
            ++sheet.version;
            continue;
        }
        if (w.colors.empty()) continue;
        Sheet& sheet = sheets_[w.id];
        sheet.used = true;
        // One that moves is as white as before, but for rounding.
        const auto close = [](const std::array<float, 4>& a, const std::array<float, 4>& b) { return std::fabs(a[0] - b[0]) + std::fabs(a[1] - b[1]) + std::fabs(a[2] - b[2]) + std::fabs(a[3] - b[3]) < 1e-3f; };
        if (sheet.mesh == s.meshes[w.first->mesh]->id() && std::ranges::equal(sheet.colors, w.colors, close)) continue;
        sheet.mesh = s.meshes[w.first->mesh]->id();
        sheet.colors = std::move(w.colors);
        sheet.ground = 0;
        ++sheet.version;
    }
    std::erase_if(sheets_, [](const auto& one) { return !one.second.used; });
    for (Whole& w : wholes)
        for (std::uint64_t& m : w.materials)
            if (m == 0) {
                m = add({.opacity = 0});
                w.see_through = true;
            }
    const std::uint64_t hidden = s.figures.empty() ? 0 : add({});
    const std::uint64_t absent = s.figures.empty() ? 0 : add({.opacity = 0});
    material_ids_ = std::move(ids);

    // A mesh with any transparent instance is slower to trace for all of them, so those get a copy of their own. So does water that is one
    // of several parts: the others are not there for its instance, and would be slower where they are.
    const auto kind_of = [](const Whole& w) { return !w.see_through ? 0u : (w.id & kWater) != 0 ? 2u : 1u; };
    const auto mesh_id = [&](std::uint32_t mesh, std::uint32_t kind) { return s.meshes[mesh]->id() << 2 | kind; };
    std::vector<std::array<bool, 3>> used(s.meshes.size());
    for (const Whole& w : wholes)
        if (!sheets_.contains(w.id)) used[w.first->mesh][kind_of(w)] = true;
    meshes_.clear();
    parts_.clear();
    parts_.reserve(s.meshes.size() + ahead_.size());
    for (std::uint32_t m = 0; m < s.meshes.size(); ++m) {
        const MeshData& d = s.meshes[m]->data();
        std::vector<RtGeometry>& parts = parts_.emplace_back();
        for (const MeshPart& p : d.parts) parts.push_back({p.first_index, p.index_count});
        for (std::uint32_t kind = 0; kind < used[m].size(); ++kind)
            if (used[m][kind])
                meshes_.push_back({.id = mesh_id(m, kind), .version = 1, .positions = d.positions, .normals = d.normals, .uvs = d.uvs, .colors = d.colors, .indices = d.indices, .geometries = parts});
    }
    // Those that nothing shows yet, built as what lets no light through.
    for (const std::shared_ptr<const Mesh>& mesh : ahead_) {
        const std::uint64_t id = mesh->id() << 2;
        if (std::ranges::any_of(meshes_, [&](const RtMesh& m) { return m.id == id; })) continue;
        const MeshData& d = mesh->data();
        std::vector<RtGeometry>& parts = parts_.emplace_back();  // room for them was made above
        for (const MeshPart& p : d.parts) parts.push_back({p.first_index, p.index_count});
        meshes_.push_back({.id = id, .version = 1, .positions = d.positions, .normals = d.normals, .uvs = d.uvs, .colors = d.colors, .indices = d.indices, .geometries = parts, .wanted = true});
    }
    const auto sheet_id = [](std::uint64_t whole) { return std::uint64_t{1} << 62 | whole; };  // no mesh has that number, and figures have the bit above it
    for (const Whole& w : wholes)
        if (const auto at = sheets_.find(w.id); at != sheets_.end()) {
            const MeshData& d = s.meshes[w.first->mesh]->data();
            meshes_.push_back({.id = sheet_id(w.id), .version = at->second.version, .positions = d.positions, .normals = d.normals, .uvs = d.uvs, .colors = at->second.colors, .indices = d.indices, .geometries = parts_[w.first->mesh]});
        }
    instances_.clear();
    part_materials_.clear();
    part_materials_.reserve(wholes.size());
    for (Whole& w : wholes) {
        part_materials_.push_back(std::move(w.materials));
        instances_.push_back({.id = w.id, .mesh = sheets_.contains(w.id) ? sheet_id(w.id) : mesh_id(w.first->mesh, kind_of(w)), .materials = part_materials_.back(), .transform = w.first->transform, .cast_shadows = w.first->cast_shadows, .camera_visible = w.first->camera_visible});
    }
    convert_figures(s, posed, hidden, absent);
    lights_.clear();
    for (const RenderLight& l : s.lights) {
        if (lights_.size() == max_lights) break;
        RtLight out{.id = l.entity.value << 2 | static_cast<std::uint64_t>(l.type), .cast_shadows = l.cast_shadows, .two_sided = l.two_sided, .position = l.position,
                    .direction = l.direction, .right = l.right, .up = l.up, .color = l.color, .intensity = l.intensity, .range = l.range, .radius = l.radius,
                    .cos_inner = l.cos_inner, .cos_outer = l.cos_outer, .half_width = l.half_width, .half_height = l.half_height, .pattern = texture(l.pattern)};
        switch (l.type) {
            case LightType::directional: out.type = RtLightType::directional; break;
            case LightType::point: out.type = RtLightType::point; break;
            case LightType::spot: out.type = RtLightType::spot; break;
            case LightType::rect: out.type = RtLightType::rect; break;
        }
        if (l.type == LightType::directional && l.pattern) {
            const std::array<float, 4> at = cloud_drift(l, s.seconds);
            out.right = {at[0], at[1], at[2]};
            out.up = {at[3], l.shade_cover, 0};
        }
        lights_.push_back(out);
    }
}

const RayScene::Stiff& RayScene::stiff(const Mesh& mesh, std::size_t part) {
    const auto [at, fresh] = stiff_.try_emplace({mesh.id(), part});
    Stiff& out = at->second;
    out.used = true;
    if (!fresh) return out;
    const MeshData& d = mesh.data();
    const std::span indices = std::span(d.indices).subspan(d.parts[part].first_index, d.parts[part].index_count);
    // Joints without weight do not count, and a vertex may name the same joint twice.
    std::optional<std::uint32_t> only;
    for (const std::uint32_t i : indices)
        for (std::size_t k = 0; k < 4; ++k)
            if (d.skin[i].weights[k] != 0 && only.value_or(d.skin[i].joints[k]) != d.skin[i].joints[k]) return out;
            else if (d.skin[i].weights[k] != 0) only = d.skin[i].joints[k];
    out.joint = only.value_or(0);
    for (const std::uint32_t i : indices) out.corners.push_back(d.positions[i]);
    return out;
}

// A figure is one instance with one BLAS, since many small ones cost more to refit and to trace. Only parts that differ in what
// rays may see of them are apart. What is hidden stays in, as triangles without size.
void RayScene::convert_figures(const RenderScene& s, const Posed& posed, std::uint64_t hidden, std::uint64_t absent) {
    for (auto& [id, g] : groups_) g.used = false;
    for (auto& [id, one] : stiff_) one.used = false;
    std::set<std::uint64_t> glowing;
    for (const RtMaterial& m : materials_)
        if (m.emissive_lights && (m.emissive.x > 0 || m.emissive.y > 0 || m.emissive.z > 0)) glowing.insert(m.id);
    std::unordered_map<EntityId, std::vector<std::uint64_t>> shown;  // materials of the parts of each mesh
    for (const RenderInstance& i : s.instances) {
        if (i.figure == kNoFigure) continue;
        auto& of = shown[i.entity];
        of.resize(s.meshes[i.mesh]->data().parts.size(), absent);
        of[i.part] = material_of_[i.material];
    }
    std::vector<const Group*> order;
    for (const RenderFigure& f : s.figures) {
        for (const std::uint64_t kind : {0u, 1u, 2u, 3u}) {
            const bool casts = (kind & 1) == 0, seen = (kind & 2) == 0;
            std::vector<RtPosedGeometry> geometries;
            std::vector<std::uint64_t> materials;
            std::vector<bool> visible;
            std::vector<std::array<float, 4>> colors;
            bool coloured = false;
            std::optional<Bounds> bounds;
            boxes_.clear();
            for (const RenderFigure::Part& part : f.parts) {
                if (part.cast_shadows != casts || part.camera_visible != seen || !part.light_visible) continue;
                const Mesh& mesh = *s.meshes[part.mesh];
                const Posed::Part at = posed.part(part.entity);
                const auto of = shown.find(part.entity);
                const auto& parts = mesh.data().parts;
                coloured |= !mesh.data().colors.empty();
                for (std::size_t p = 0; p < parts.size(); ++p) {
                    if (mesh.data().colors.empty()) colors.resize(colors.size() + at.vertices, {1, 1, 1, 1});
                    else colors.insert(colors.end(), mesh.data().colors.begin(), mesh.data().colors.end());
                    geometries.push_back({.positions = at.first, .previous = at.first + at.vertices * 3, .attributes = at.first + at.vertices * 6, .vertex_count = at.vertices,
                                          .indices = at.indices + parts[p].first_index, .index_count = parts[p].index_count});
                    materials.push_back(of != shown.end() ? of->second[p] : part.visible ? absent : hidden);
                    visible.push_back(part.visible);
                    if (part.visible && glowing.contains(materials.back()))
                        if (const Stiff& one = stiff(mesh, p); !one.corners.empty()) geometries.back().rest = one.corners, geometries.back().bone = f.joints[part.first_joint + one.joint];
                }
                for (const Mesh::JointBounds& j : mesh.joint_bounds()) {
                    Bounds b = transform_bounds(f.joints[part.first_joint + j.joint], j.bounds);
                    if (!part.visible) {  // see skin.slang: its first vertex, taken by its first joint
                        const Vec3 point = transform_point(f.joints[part.first_joint], mesh.data().positions.front());
                        b = {point, point};
                    }
                    bounds = bounds ? merge(*bounds, b) : b;
                    boxes_.push_back(b);
                }
            }
            if (geometries.empty()) continue;
            const std::uint64_t id = std::uint64_t{1} << 63 | kind << 61 | f.entity.value;
            Group& g = groups_[id];
            g.used = true;
            const bool other = g.version == 0 || g.layout != posed.layout() || g.geometries != geometries;
            if (other) {
                ++g.version;
                g.layout = posed.layout();
                g.colors = coloured ? std::move(colors) : decltype(colors){};
            }
            g.geometries = std::move(geometries);
            g.materials = std::move(materials);
            g.visible = std::move(visible);
            g.shape.look(boxes_, other);
            if (other) g.built = g.visible;
            // What was hidden at the build was one point then, so the tree has nothing to tell its triangles apart by.
            bool unknown = false;
            for (std::size_t i = 0; i < g.visible.size(); ++i) unknown |= g.visible[i] && !g.built[i];
            if (unknown) {
                g.shape.renew();
                g.built = g.visible;
            }
            order.push_back(&g);
            meshes_.push_back({.id = id, .version = g.version, .pose = f.pose, .deforming = true, .colors = g.colors,
                               .posed = {.buffer = posed.buffer(), .geometries = g.geometries, .min = bounds->min, .max = bounds->max, .shape = 0}});
            instances_.push_back({.id = id, .mesh = id, .materials = g.materials, .transform = f.transform, .cast_shadows = casts, .camera_visible = seen});
        }
    }
    std::erase_if(groups_, [](const auto& g) { return !g.second.used; });
    std::erase_if(stiff_, [](const auto& one) { return !one.second.used; });
    // The one whose tree fits worst gets another. One per picture, or a crowd that jumps would cost several milliseconds at once.
    Group* worst = nullptr;
    for (auto& [id, g] : groups_)
        if (g.shape.worn() && (worst == nullptr || g.shape.wear() > worst->shape.wear())) worst = &g;
    if (worst != nullptr) {
        worst->shape.renew();
        worst->built = worst->visible;
    }
    for (std::size_t i = 0; i < order.size(); ++i) meshes_[meshes_.size() - order.size() + i].posed.shape = order[i]->shape.number();
}

Result<RtFrame> RayScene::update(rhi::CommandList& list, const std::shared_ptr<const RenderScene>& scene, const Posed& posed, std::size_t max_lights, bool forget, float spill) {
    const bool converted = scene_ != scene || spill_ != spill;
    spill_ = spill;
    if (converted) {
        convert(*scene, posed, max_lights);
        scene_ = scene;  // keeps the memory that the spans point to
    }
    auto frame = rt_->update(list, {.meshes = meshes_, .textures = texture_list_, .materials = materials_, .instances = instances_, .lights = lights_, .sky = sky_, .reset_history = forget});
    if (!frame) {
        scene_ = nullptr;
        return frame;
    }
    waiting_ = frame->stats.waiting_meshes != 0;
    if (converted || !frame->changes.empty() || frame->all_changed) note_moved(*frame);
    return frame;
}

void RayScene::note_moved(const RtFrame& frame) {
    // The ray scene does not tell when an instance begins or stops to throw shadows, nor which of those that moved do.
    std::vector<std::pair<std::uint64_t, bool>> casts;
    casts.reserve(instances_.size());
    for (const RtInstance& n : instances_) casts.emplace_back(n.id, n.cast_shadows && (n.id & kWater) == 0);
    std::unordered_map<std::uint64_t, bool> changed;  // whether it did or does
    for (const radiance::RtChange& c : frame.changes)
        if (c.kind != radiance::RtChangeKind::light && (c.kind != radiance::RtChangeKind::material || c.opacity_before != c.opacity_after)) changed.emplace(c.id, false);
    if (!changed.empty())
        for (const auto* list : {&casts, &casts_})
            for (const auto& [id, cast] : *list)
                if (cast)
                    if (const auto at = changed.find(id); at != changed.end()) at->second = true;
    for (const radiance::RtChange& c : frame.changes) {
        if (c.kind == radiance::RtChangeKind::light) continue;
        if (const auto at = changed.find(c.id); at != changed.end() && at->second) moved_.boxes.push_back({c.min, c.max});
    }
    const bool same_order = std::ranges::equal(casts, casts_, {}, [](const auto& c) { return c.first; }, [](const auto& c) { return c.first; });
    if (same_order) {
        moved_.anywhere |= casts != casts_;
    } else {
        const std::unordered_map<std::uint64_t, bool> before(casts_.begin(), casts_.end());
        moved_.anywhere |= std::ranges::any_of(casts, [&](const auto& c) {
            const auto at = before.find(c.first);
            return at != before.end() && at->second != c.second;
        });
    }
    moved_.anywhere |= frame.all_changed || moved_.boxes.size() > 8192;
    if (moved_.anywhere) moved_.boxes.clear();
    casts_ = std::move(casts);
}

}  // namespace aether::render
