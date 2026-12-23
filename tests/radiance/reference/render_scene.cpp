// Renders one of the scenes in benchmarks/ with the reference path tracer and writes an EXR that
// benchmarks/compare/compare.py reads. Interrupted images continue: the state is kept beside the output.
//
//   reference_render <scene.json> <out.exr> [--camera main] [--samples 1024] [--seconds 45] [--model engine|separate]
//                    [--bounces first last] [--seed 1] [--size 640 360] [--frame 0]
//
// The JSON decides on materials, lights, sky and camera; the GLB beside it only gives geometry. See benchmarks/README.md.
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <numbers>

#include "aether/assets/import.h"
#include "aether/core/json.h"
#include "aether/platform/files.h"
#include "aether/radiance/reference.h"
#include "aether/shader/compiler.h"

using namespace aether;
using namespace aether::radiance;
namespace {

[[noreturn]] void stop(const std::string& why) {
    std::fprintf(stderr, "reference_render: %s\n", why.c_str());
    std::exit(1);
}
template <class E>
[[noreturn]] void stop_with(const E& errors) {
    if constexpr (requires { errors.message; }) stop(errors.path + ": " + errors.message);
    else {
        std::string all;
        for (const Error& e : errors) all += e.path + ": " + e.message + "\n";
        stop(all);
    }
}
template <class T, class E>
T must(std::expected<T, E> value) {
    if (!value) stop_with(value.error());
    if constexpr (!std::is_void_v<T>) return std::move(*value);
}

const Json& at(const Json& j, std::string_view key) {
    const Json* v = j.find(key);
    if (v == nullptr) stop("the scene lacks '" + std::string(key) + "'");
    return *v;
}
float number(const Json& j, std::string_view key) { return static_cast<float>(at(j, key).as_number().value_or(0)); }
std::string text(const Json& j, std::string_view key) {
    const std::string* s = at(j, key).as_string();
    if (s == nullptr) stop("'" + std::string(key) + "' is not text");
    return *s;
}
Vec3 vec3(const Json& j, std::string_view key) {
    const auto* a = at(j, key).as_array();
    if (a == nullptr || a->size() != 3) stop("'" + std::string(key) + "' is not a vector");
    return {static_cast<float>((*a)[0].as_number().value_or(0)), static_cast<float>((*a)[1].as_number().value_or(0)), static_cast<float>((*a)[2].as_number().value_or(0))};
}
Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
Vec3 unit(Vec3 a) {
    const float l = std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z);
    return {a.x / l, a.y / l, a.z / l};
}

struct Sky { std::uint32_t width = 0, height = 0; std::vector<std::array<float, 4>> texels; };
Sky read_hdr(const std::string& bytes) {  // Radiance RGBE, flat or run-length encoded by channel
    std::size_t p = bytes.find("\n\n");
    if (!bytes.starts_with("#?") || p == std::string::npos) stop("not a Radiance file");
    p += 2;
    const std::size_t end = bytes.find('\n', p);
    Sky sky;
    if (std::sscanf(bytes.substr(p, end - p).c_str(), "-Y %u +X %u", &sky.height, &sky.width) != 2) stop("unexpected .hdr orientation");
    p = end + 1;
    const auto byte = [&]() -> std::uint32_t { 
        if (p >= bytes.size()) stop("the .hdr is cut short");
        return static_cast<std::uint8_t>(bytes[p++]);
    };
    for (std::uint32_t y = 0; y < sky.height; ++y) {
        std::vector<std::uint32_t> row(std::size_t{sky.width} * 4);  // by texel
        const bool packed = p + 4 <= bytes.size() && bytes[p] == 2 && bytes[p + 1] == 2 && static_cast<std::uint8_t>(bytes[p + 2]) < 128;
        if (packed) {
            p += 4;
            for (std::size_t c = 0; c < 4; ++c)
                for (std::size_t x = 0; x < sky.width;) {
                    std::uint32_t n = byte();
                    const bool run = n > 128;
                    if (run) n -= 128;
                    const std::uint32_t value = run ? byte() : 0;
                    for (; n > 0 && x < sky.width; --n) row[x++ * 4 + c] = run ? value : byte();
                }
        } else for (std::uint32_t& v : row) v = byte();
        for (std::size_t x = 0; x < sky.width; ++x) {
            const std::uint32_t e = row[x * 4 + 3];
            const float scale = e == 0 ? 0 : std::ldexp(1.0f, static_cast<int>(e) - 136);
            sky.texels.push_back({static_cast<float>(row[x * 4]) * scale, static_cast<float>(row[x * 4 + 1]) * scale, static_cast<float>(row[x * 4 + 2]) * scale, 1});
        }
    }
    return sky;
}

struct Options {
    std::filesystem::path scene, out;
    std::string camera = "main";
    std::uint32_t samples = 1024;
    double seconds = 45;
    float frame = 0;  // of the scene's animation
    ReferenceSettings settings;
};
Options parse(int argc, char** argv) {
    Options o;
    if (argc < 3) stop("usage: reference_render <scene.json> <out.exr> [options]; see the top of render_scene.cpp");
    o.scene = argv[1];
    o.out = argv[2];
    int i = 3;
    const auto next = [&]() -> std::string {
        if (i >= argc) stop("a value is missing at the end");
        return argv[i++];
    };
    const auto count = [&] {
        const std::string s = next();
        std::uint32_t v = 0;
        if (const auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), v); error != std::errc{} || end != s.data() + s.size()) stop("'" + s + "' is not a count");
        return v;
    };
    while (i < argc) {
        const std::string key = next();
        if (key == "--camera") o.camera = next();
        else if (key == "--samples") o.samples = count();
        else if (key == "--seconds") o.seconds = count();
        else if (key == "--seed") o.settings.seed = count();
        else if (key == "--model") {
            const std::string m = next();
            if (m != "engine" && m != "separate") stop("the model is engine or separate");
            o.settings.model = m == "engine" ? ReferenceSettings::Model::engine : ReferenceSettings::Model::separate;
        } else if (key == "--bounces") { o.settings.first_bounce = count(); o.settings.last_bounce = count(); }
        else if (key == "--frame") o.frame = static_cast<float>(count());
        else if (key == "--size") { o.settings.width = count(); o.settings.height = count(); }
        else stop("unknown option " + key);
    }
    return o;
}

}  // namespace

int main(int argc, char** argv) {
    const Options o = parse(argc, argv);
    const std::filesystem::path folder = std::filesystem::absolute(o.scene).parent_path();
    const std::string scene_text = must(platform::read_file(o.scene));
    const Json doc = must(parse_json(scene_text));
    const std::string geometry_file = text(doc, "geometry");
    const auto bundle = must(assets::read_source(folder, geometry_file));
    assets::ImportSettings import;
    import.max_lods = 1;
    import.ray_proxy_ratio = 1;
    import.compression = assets::TextureCompression::none;
    const assets::Model model = must(assets::import_source(bundle, import));

    // What the animation says at the chosen frame, by name.
    std::map<std::string, Vec3> moved;
    std::map<std::string, bool> switched;
    const Json& animation = at(doc, "animation");
    for (const Json& object : *at(animation, "objects").as_array()) {
        const auto& keys = *at(object, "keys").as_array();
        std::size_t k = 0;
        while (k + 2 < keys.size() && number(keys[k + 1], "frame") <= o.frame) ++k;
        const Json &a = keys[k], &b = keys[std::min(k + 1, keys.size() - 1)];
        const float from = number(a, "frame"), to = number(b, "frame"), t = to > from ? std::clamp((o.frame - from) / (to - from), 0.0f, 1.0f) : 0;
        const Vec3 p = vec3(a, "translation"), q = vec3(b, "translation");
        moved[text(object, "node")] = {std::lerp(p.x, q.x, t), std::lerp(p.y, q.y, t), std::lerp(p.z, q.z, t)};  // none of them turns
    }
    for (const Json& light : *at(animation, "lights").as_array())
        for (const Json& key : *at(light, "keys").as_array())
            if (number(key, "frame") <= o.frame) switched[text(light, "name")] = at(key, "on").as_bool().value_or(true);
    const auto off = [&](const std::string& name) { return switched.contains(name) && !switched[name]; };

    // Materials by name, from the JSON.
    std::vector<RtMaterial> materials;
    std::map<std::string, std::uint64_t> material_ids;
    for (const auto& [name, m] : *at(doc, "materials").as_object()) {
        const std::uint64_t id = 1000 + materials.size();
        material_ids[name] = id;
        // Their specular of 0.5 is a reflectance of 0.04, which is 1 here.
        materials.push_back({.id = id, .base_color = vec3(m, "base_color"), .emissive = off(name) ? Vec3{} : vec3(m, "emissive_nits"), .roughness = number(m, "roughness"), .metallic = number(m, "metallic"),
                             .specular = 2 * number(m, "specular")});
    }
    struct Part { std::vector<std::uint32_t> indices; std::vector<RtGeometry> geometries; std::vector<std::uint64_t> materials; std::vector<std::array<float, 2>> uvs; };
    std::vector<Part> parts;
    std::vector<RtMesh> meshes;
    for (const auto& mesh : model.meshes) {
        Part& p = parts.emplace_back();
        for (const auto& s : mesh.submeshes) {
            const auto& lod = s.lods[0];
            p.geometries.push_back({static_cast<std::uint32_t>(p.indices.size()), lod.index_count});
            p.indices.insert(p.indices.end(), mesh.indices.begin() + lod.index_offset, mesh.indices.begin() + lod.index_offset + lod.index_count);
            const std::string name = s.material < 0 ? "" : model.materials[static_cast<std::size_t>(s.material)].name;
            const auto found = material_ids.find(name);
            if (found == material_ids.end()) stop("the JSON has no material '" + name + "'");
            p.materials.push_back(found->second);
        }
        for (const auto& uv : mesh.uv0) p.uvs.push_back({uv.x, uv.y});
    }
    for (std::size_t i = 0; i < model.meshes.size(); ++i)
        meshes.push_back({.id = i + 1, .version = 1, .positions = model.meshes[i].positions, .normals = model.meshes[i].normals, .uvs = parts[i].uvs, .indices = parts[i].indices, .geometries = parts[i].geometries});
    std::vector<Mat4> world;
    std::vector<RtInstance> instances;
    for (const auto& node : model.nodes) {
        const auto move = moved.find(node.name);
        const Mat4 local = compose(move != moved.end() ? move->second : node.local.position, node.local.rotation, node.local.scale);
        world.push_back(node.parent < 0 ? local : world[static_cast<std::size_t>(node.parent)] * local);
        if (node.mesh >= 0) instances.push_back({.id = 10000 + instances.size(), .mesh = static_cast<std::uint64_t>(node.mesh) + 1, .materials = parts[static_cast<std::size_t>(node.mesh)].materials, .transform = world.back()});
    }

    std::vector<RtLight> lights;
    for (const Json& l : *at(doc, "lights").as_array()) {
        const std::string type = text(l, "type");
        RtLight light{.id = 100 + lights.size(), .color = vec3(l, "color")};
        if (type == "sun") {
            const Vec3 to = unit(vec3(l, "direction_to_sun"));
            light.type = RtLightType::directional;
            light.direction = {-to.x, -to.y, -to.z};
            light.intensity = number(l, "illuminance_lux");
            light.radius = number(l, "angular_diameter_deg") * std::numbers::pi_v<float> / 360;
        } else if (type == "point") {
            light.type = RtLightType::point;
            light.position = vec3(l, "position");
            light.intensity = number(l, "candela");
            light.radius = l.find("radius") != nullptr ? number(l, "radius") : 0;
        } else if (type == "rect") {
            light.type = RtLightType::rect;
            light.position = vec3(l, "position");
            light.direction = unit(vec3(l, "direction"));
            light.right = unit(cross(light.direction, vec3(l, "up")));
            light.up = cross(light.right, light.direction);
            light.intensity = number(l, "luminance_nits");
            light.half_width = number(l, "width") / 2;
            light.half_height = number(l, "height") / 2;
            light.two_sided = at(l, "two_sided").as_bool().value_or(false);
        } else stop("unknown light type " + type);
        if (off(text(l, "name"))) light.intensity = 0;
        light.camera_visible = l.find("camera_visible") != nullptr && l.find("camera_visible")->as_bool().value_or(false);
        lights.push_back(light);
    }
    Sky texels;
    RtSky sky;
    const Json& sky_doc = at(doc, "sky");
    std::string key = scene_text + std::string(std::string_view(bundle.bytes)) + std::to_string(o.frame);
    if (const std::string type = text(sky_doc, "type"); type == "uniform") sky = {.kind = RtSky::Kind::uniform, .radiance = vec3(sky_doc, "radiance_nits")};
    else if (type == "latlong") {
        const std::string bytes = must(platform::read_file(folder / text(sky_doc, "file")));
        key += bytes;
        texels = read_hdr(bytes);
        sky = {.kind = RtSky::Kind::panorama, .version = 1, .width = texels.width, .height = texels.height, .texels = texels.texels};
    }

    ReferenceCamera camera;
    bool found = false;
    for (const Json& c : *at(doc, "cameras").as_array()) {
        if (text(c, "name") != o.camera) continue;
        const Vec3 eye = vec3(c, "position"), target = vec3(c, "target"), back = unit({eye.x - target.x, eye.y - target.y, eye.z - target.z}), right = unit(cross(vec3(c, "up"), back)), up = cross(back, right);
        camera = {.transform = {{right.x, right.y, right.z, 0, up.x, up.y, up.z, 0, back.x, back.y, back.z, 0, eye.x, eye.y, eye.z, 1}}, .fov_y = number(c, "vfov_deg") * std::numbers::pi_v<float> / 180};
        found = true;
    }
    if (!found) stop("no camera '" + o.camera + "'");

    Logger logger;
    rhi::Device device = must(rhi::Device::create({.logger = &logger}));
    const std::filesystem::path root = AETHER_SHADER_ROOT;
    shader::Compiler compiler{{.cache_dir = {}, .module_dir = {}, .logger = &logger}};
    const auto compile = [&](const std::filesystem::path& source) {
        auto out = compiler.compile({.source = source, .include_dirs = {root, root / "radiance/rt_scene"}});
        if (!out.program) stop(out.diagnostics.empty() ? "a shader failed" : out.diagnostics.front().message);
        return std::move(*out.program);
    };
    const rhi::ShaderProgram path_trace = compile(root / "radiance/reference/path_trace.slang"), table = compile(root / "brdf_table.slang");
    RtScene scene = must(RtScene::create(device));
    for (std::uint32_t waiting = 1; waiting > 0;) {
        auto list = must(device.begin_commands());
        const RtFrame frame = must(scene.update(list, {.meshes = meshes, .textures = {}, .materials = materials, .instances = instances, .lights = lights, .sky = sky}));
        waiting = frame.stats.waiting_meshes + frame.stats.compacted;
        must(device.wait(must(device.submit(std::move(list))), std::chrono::seconds(30)));
    }
    ReferenceTracer tracer = must(ReferenceTracer::create(device, scene, {.path_trace = path_trace, .brdf_table = table}));
    must(tracer.start(o.settings, camera));
    const std::filesystem::path state = o.out.string() + ".state";
    if (std::filesystem::exists(state)) {
        if (const auto loaded = tracer.load(must(platform::read_file(state)), key); !loaded) std::printf("the saved state does not fit and is replaced\n");
    }
    const auto earlier = tracer.image();  // fails without samples, that is without a saved state
    const double rays_before = earlier ? earlier->rays : 0;
    const ReferenceProgress p = must(tracer.advance(o.samples, o.seconds));
    must(platform::write_file_atomic(state, must(tracer.save(key))));
    const ReferenceImage image = must(tracer.image());
    must(platform::write_file_atomic(o.out, must(write_exr(image.width, image.height, exr_channels(image)))));
    std::printf("%s %s: %u of %u samples, %.1f s here, %.0f M rays/s, longest submission %.1f ms\n", text(doc, "name").c_str(), o.camera.c_str(), p.samples, o.samples, p.gpu_ms / 1000, p.gpu_ms > 0 ? (image.rays - rays_before) / p.gpu_ms / 1000 : 0,
                p.longest_submission_ms);
    return p.done ? 0 : 3;  // 3: run it again
}
