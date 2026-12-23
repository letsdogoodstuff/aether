#include "benchmark_scene.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "aether/core/json.h"
#include "aether/platform/files.h"

namespace lab {
using namespace aether;
using namespace aether::radiance;
namespace {

float number(const Json* v, float otherwise = 0) { return v != nullptr && v->as_number() ? static_cast<float>(*v->as_number()) : otherwise; }
float number(const Json& v) { return number(&v); }
std::string text(const Json* v) { return v != nullptr && v->as_string() != nullptr ? *v->as_string() : std::string(); }
const Json::Array& array(const Json* v) {
    static const Json::Array none;
    return v != nullptr && v->as_array() != nullptr ? *v->as_array() : none;
}
Vec3 vec3(const Json* v) {
    const auto& a = array(v);
    return a.size() < 3 ? Vec3{} : Vec3{number(a[0]), number(a[1]), number(a[2])};
}
Quat quat(const Json* v) {
    const auto& a = array(v);
    return a.size() < 4 ? Quat{} : Quat{number(a[0]), number(a[1]), number(a[2]), number(a[3])};
}
Vec3 times(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
std::size_t index(const Json* v) { return v != nullptr && v->as_uint() ? static_cast<std::size_t>(*v->as_uint()) : 0; }

}  // namespace

Result<BenchmarkScene> BenchmarkScene::load(const std::filesystem::path& path) {
    auto side_text = platform::read_file(path);
    if (!side_text) return std::unexpected(side_text.error());
    const auto side = parse_json(*side_text);
    if (!side) return std::unexpected(side.error());
    const auto glb = platform::read_file(path.parent_path() / text(side->find("geometry")));
    if (!glb) return std::unexpected(glb.error());
    std::uint32_t json_size = 0;
    std::memcpy(&json_size, glb->data() + 12, 4);
    const auto doc = parse_json(std::string_view(*glb).substr(20, json_size));
    if (!doc) return std::unexpected(doc.error());
    const char* blob = glb->data() + 20 + json_size + 8;

    BenchmarkScene s;
    s.name = text(side->find("name"));
    // Materials come from the side file, which has them in the units used here. Specular 0.5 there is F0 = 0.04, our 1.
    for (const Json& m : array(doc->find("materials"))) {
        const Json* v = side->find("materials")->find(text(m.find("name")));
        s.materials_.push_back({.id = s.materials_.size() + 1, .base_color = vec3(v->find("base_color")), .emissive = vec3(v->find("emissive_nits")),
            .roughness = number(v->find("roughness")), .metallic = number(v->find("metallic")), .specular = number(v->find("specular")) * 2});
        s.material_names_.push_back(text(m.find("name")));
    }
    const auto& accessors = array(doc->find("accessors"));
    const auto& views = array(doc->find("bufferViews"));
    const auto read = [&]<class T>(const Json* accessor, std::vector<T>& out) {
        const Json& a = accessors[index(accessor)];
        const std::size_t count = index(a.find("count")), at = out.size();
        out.resize(at + count);
        std::memcpy(out.data() + at, blob + index(views[index(a.find("bufferView"))].find("byteOffset")), count * sizeof(T));
    };
    for (const Json& m : array(doc->find("meshes"))) {
        Mesh mesh;
        for (const Json& p : array(m.find("primitives"))) {
            const auto base = static_cast<std::uint32_t>(mesh.positions.size()), first = static_cast<std::uint32_t>(mesh.indices.size());
            const Json* attributes = p.find("attributes");
            read(attributes->find("POSITION"), mesh.positions);
            read(attributes->find("NORMAL"), mesh.normals);
            read(attributes->find("TEXCOORD_0"), mesh.uvs);
            read(p.find("indices"), mesh.indices);
            for (std::size_t i = first; i < mesh.indices.size(); ++i) mesh.indices[i] += base;
            mesh.geometries.push_back({first, static_cast<std::uint32_t>(mesh.indices.size()) - first});
            mesh.materials.push_back(index(p.find("material")) + 1);
        }
        s.meshes_.push_back(std::move(mesh));
    }
    for (const Json& n : array(doc->find("nodes")))
        if (n.find("mesh") != nullptr) s.objects_.push_back({text(n.find("name")), index(n.find("mesh")), vec3(n.find("translation")), quat(n.find("rotation"))});
    if (const Json* special = side->find("objects"))
        for (Object& o : s.objects_)
            if (const Json* one = special->find(o.name); one != nullptr && one->find("cast_shadows") != nullptr) o.cast_shadows = one->find("cast_shadows")->as_bool().value_or(true);

    for (const Json& l : array(side->find("lights"))) {
        RtLight light{.id = s.lights_.size() + 1, .color = vec3(l.find("color"))};
        const std::string type = text(l.find("type"));
        if (type == "sun") {
            light.type = RtLightType::directional;
            light.direction = times(vec3(l.find("direction_to_sun")), -1);
            light.intensity = number(l.find("illuminance_lux"));
            light.radius = number(l.find("angular_diameter_deg")) / 2 * 0.017453293f;
        } else if (type == "point") {
            light.type = RtLightType::point;
            light.position = vec3(l.find("position"));
            light.intensity = number(l.find("candela"));
            light.radius = number(l.find("radius"));
        } else if (type == "rect") {
            light.type = RtLightType::rect;
            light.position = vec3(l.find("position"));
            light.direction = vec3(l.find("direction"));
            light.up = vec3(l.find("up"));
            const Vec3 d = light.direction, u = light.up;
            light.right = {d.y * u.z - d.z * u.y, d.z * u.x - d.x * u.z, d.x * u.y - d.y * u.x};
            light.intensity = number(l.find("luminance_nits"));
            light.two_sided = l.find("two_sided")->as_bool().value_or(false);
            light.camera_visible = l.find("camera_visible")->as_bool().value_or(false);
            light.half_width = number(l.find("width")) / 2;
            light.half_height = number(l.find("height")) / 2;
        } else {
            return fail(ErrorCode::invalid_value, "unknown light type '" + type + "'", s.name);
        }
        s.lights_.push_back(light);
        s.light_names_.push_back(text(l.find("name")));
    }

    const Json* sky = side->find("sky");
    const std::string sky_type = text(sky->find("type"));
    if (sky_type == "uniform") s.sky_ = {.kind = RtSky::Kind::uniform, .radiance = vec3(sky->find("radiance_nits"))};
    if (sky_type == "latlong") {
        const auto hdr = platform::read_file(path.parent_path() / text(sky->find("file")));
        if (!hdr) return std::unexpected(hdr.error());
        const auto width = static_cast<std::uint32_t>(index(sky->find("width"))), height = static_cast<std::uint32_t>(index(sky->find("height")));
        const std::size_t count = std::size_t{width} * height, start = hdr->size() - count * 4;  // flat RGBE after the header
        for (std::size_t i = 0; i < count; ++i) {
            const auto* p = reinterpret_cast<const unsigned char*>(hdr->data()) + start + i * 4;
            const float scale = p[3] == 0 ? 0 : std::ldexp(1.0f, p[3] - 128 - 8);
            s.sky_texels_.push_back({(static_cast<float>(p[0]) + 0.5f) * scale, (static_cast<float>(p[1]) + 0.5f) * scale, (static_cast<float>(p[2]) + 0.5f) * scale, 1});
        }
        s.sky_ = {.kind = RtSky::Kind::panorama, .version = 1, .width = width, .height = height};
    }

    const float exposure = number(side->find("exposure")->find("multiplier"));
    for (const Json& c : array(side->find("cameras")))
        s.cameras.push_back({text(c.find("name")), vec3(c.find("position")), vec3(c.find("target")), number(c.find("vfov_deg")) * 0.017453293f, number(c.find("exposure_multiplier"), exposure)});
    for (const Json& r : array(side->find("regions"))) {
        Region region{text(r.find("name")), text(r.find("camera")), {}};
        for (const Json& p : array(r.find("polygon"))) region.polygon.push_back({number(array(&p)[0]), number(array(&p)[1])});
        s.regions.push_back(std::move(region));
    }
    const Json* animation = side->find("animation");
    s.frames = static_cast<int>(number(animation->find("frames"), 1));
    for (const Json& o : array(animation->find("objects")))
        for (const Json& k : array(o.find("keys"))) s.moves_[text(o.find("node"))].push_back({number(k.find("frame")), vec3(k.find("translation")), quat(k.find("rotation"))});
    for (const Json& l : array(animation->find("lights")))
        for (const Json& k : array(l.find("keys"))) s.switches_[text(l.find("name"))].push_back({number(k.find("frame")), k.find("on")->as_bool().value_or(true)});
    return s;
}

const Camera* BenchmarkScene::camera(std::string_view wanted) const {
    const auto at = std::ranges::find(cameras, wanted, &Camera::name);
    return at == cameras.end() ? nullptr : &*at;
}

RtSceneInput BenchmarkScene::at(int frame) {
    const auto time = static_cast<float>(frame), moving = static_cast<float>(hold.value_or(frame));
    mesh_views_.clear();
    instance_views_.clear();
    light_views_ = lights_;
    for (std::size_t i = 0; i < meshes_.size(); ++i) {
        const Mesh& m = meshes_[i];
        mesh_views_.push_back({.id = i + 1, .version = 1, .positions = m.positions, .normals = m.normals, .uvs = m.uvs, .indices = m.indices, .geometries = m.geometries});
    }
    for (std::size_t i = 0; i < objects_.size(); ++i) {
        const Object& o = objects_[i];
        Vec3 position = o.position;
        Quat rotation = o.rotation;
        if (const auto move = moves_.find(o.name); move != moves_.end()) {
            const auto& keys = move->second;
            std::size_t k = 0;
            while (k + 2 < keys.size() && keys[k + 1].frame <= moving) ++k;
            const Key &a = keys[k], &b = keys[std::min(k + 1, keys.size() - 1)];
            const float t = b.frame > a.frame ? std::clamp((moving - a.frame) / (b.frame - a.frame), 0.0f, 1.0f) : 0;
            const auto mix = [t](float x, float y) { return x * (1 - t) + y * t; };
            position = {mix(a.position.x, b.position.x), mix(a.position.y, b.position.y), mix(a.position.z, b.position.z)};
            rotation = a.rotation;
        }
        if (const auto by = offset.find(o.name); by != offset.end()) position = {position.x + by->second.x, position.y + by->second.y, position.z + by->second.z};
        instance_views_.push_back({.id = i + 1, .mesh = o.mesh + 1, .materials = meshes_[o.mesh].materials, .transform = compose(position, rotation, {1, 1, 1}), .cast_shadows = o.cast_shadows});
    }
    for (std::size_t i = 0; i < light_views_.size(); ++i) {
        if (const auto s = switches_.find(light_names_[i]); s != switches_.end())
            for (const Switch& k : s->second)
                if (k.frame <= time) light_views_[i].intensity = k.on ? lights_[i].intensity : 0;
        if (const auto s = light_scale.find(light_names_[i]); s != light_scale.end()) light_views_[i].intensity *= s->second;
    }
    material_views_ = materials_;  // an emissive one can be switched like a light
    for (std::size_t i = 0; i < material_views_.size(); ++i)
        if (const auto s = switches_.find(material_names_[i]); s != switches_.end())
            for (const Switch& k : s->second)
                if (k.frame <= time) material_views_[i].emissive = k.on ? materials_[i].emissive : Vec3{};
    sky_.texels = sky_texels_;
    return {.meshes = mesh_views_, .materials = material_views_, .instances = instance_views_, .lights = light_views_, .sky = sky_};
}

}  // namespace lab
