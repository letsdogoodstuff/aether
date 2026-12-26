#include "aether/scene/schema.h"
#include "aether/terrain/terrain.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cfloat>
#include <cmath>
#include <format>
#include <numbers>

namespace aether::scene {
namespace {

constexpr std::size_t kMaxStringBytes = 4096;
constexpr std::size_t kMaxNameBytes = 255;
constexpr float kMaxCoordinate = 1e9f;
constexpr float kPi = std::numbers::pi_v<float>;

struct Range {
    std::optional<float> min{};
    std::optional<float> max{};
};

template <class T>
struct MemberTraits;
template <class C, class M>
struct MemberTraits<M C::*> {
    using Component = C;
    using Type = M;
};

template <auto Member>
FieldSchema field(std::string_view name, FieldType type, std::string_view unit, Range range, std::string_view doc) {
    using C = typename MemberTraits<decltype(Member)>::Component;
    using M = typename MemberTraits<decltype(Member)>::Type;
    FieldSchema out;
    out.name = name;
    out.type = type;
    out.unit = unit;
    out.min = range.min;
    out.max = range.max;
    out.doc = doc;
    out.get = [](const ComponentValue& value) -> FieldValue { return std::get<C>(value).*Member; };
    out.set = [](ComponentValue& value, const FieldValue& in) { std::get<C>(value).*Member = std::get<M>(in); };
    out.default_value = C{}.*Member;
    return out;
}

constexpr std::array<std::string_view, 2> kProjections{"perspective", "orthographic"};

FieldSchema projection_field() {
    FieldSchema out;
    out.name = "projection";
    out.type = FieldType::enumeration;
    out.enum_values = {kProjections.begin(), kProjections.end()};
    out.doc = "Camera projection";
    out.default_value = std::string(kProjections[0]);
    out.get = [](const ComponentValue& value) -> FieldValue {
        const auto index = static_cast<std::size_t>(std::get<Camera>(value).projection);
        return std::string(index < kProjections.size() ? kProjections[index] : "invalid");
    };
    out.set = [](ComponentValue& value, const FieldValue& in) {
        std::get<Camera>(value).projection =
            std::get<std::string>(in) == kProjections[1] ? Projection::orthographic : Projection::perspective;
    };
    return out;
}

constexpr std::array<std::string_view, 3> kAlphaModes{"opaque", "mask", "blend"};

FieldSchema alpha_mode_field() {
    FieldSchema out;
    out.name = "alpha_mode";
    out.type = FieldType::enumeration;
    out.enum_values = {kAlphaModes.begin(), kAlphaModes.end()};
    out.doc = "How opacity and the base colour texture's alpha are used: ignored; tested against alpha_cutoff; or blended, for glass and thin cloth: opacity is how much of the surface's own colour shows, its reflection stays. A window: opacity 0.1, roughness 0";
    out.default_value = std::string(kAlphaModes[0]);
    out.get = [](const ComponentValue& value) -> FieldValue {
        const auto index = static_cast<std::size_t>(std::get<Material>(value).alpha_mode);
        return std::string(index < kAlphaModes.size() ? kAlphaModes[index] : "invalid");
    };
    out.set = [](ComponentValue& value, const FieldValue& in) {
        const auto found = std::ranges::find(kAlphaModes, std::get<std::string>(in));
        std::get<Material>(value).alpha_mode =
            static_cast<AlphaMode>(found == kAlphaModes.end() ? 0 : found - kAlphaModes.begin());
    };
    return out;
}

constexpr std::array<std::string_view, 2> kFogShapes{"box", "sphere"};
constexpr std::array<std::string_view, 4> kColliderShapes{"box", "sphere", "capsule", "mesh"};

FieldSchema fog_shape_field() {
    FieldSchema out;
    out.name = "shape";
    out.type = FieldType::enumeration;
    out.enum_values = {kFogShapes.begin(), kFogShapes.end()};
    out.doc = "sphere: the ball that fits into the box";
    out.default_value = std::string(kFogShapes[0]);
    out.get = [](const ComponentValue& value) -> FieldValue {
        const auto index = static_cast<std::size_t>(std::get<FogVolume>(value).shape);
        return std::string(index < kFogShapes.size() ? kFogShapes[index] : "invalid");
    };
    out.set = [](ComponentValue& value, const FieldValue& in) {
        const auto found = std::ranges::find(kFogShapes, std::get<std::string>(in));
        std::get<FogVolume>(value).shape = static_cast<FogShape>(found == kFogShapes.end() ? 0 : found - kFogShapes.begin());
    };
    return out;
}

FieldSchema collider_shape_field() {
    FieldSchema out;
    out.name = "shape";
    out.type = FieldType::enumeration;
    out.enum_values = {kColliderShapes.begin(), kColliderShapes.end()};
    out.doc = "mesh: the triangles of an asset; a dynamic body takes their convex hull";
    out.default_value = std::string(kColliderShapes[0]);
    out.get = [](const ComponentValue& value) -> FieldValue {
        const auto index = static_cast<std::size_t>(std::get<Collider>(value).shape);
        return std::string(index < kColliderShapes.size() ? kColliderShapes[index] : "invalid");
    };
    out.set = [](ComponentValue& value, const FieldValue& in) {
        const auto found = std::ranges::find(kColliderShapes, std::get<std::string>(in));
        std::get<Collider>(value).shape = static_cast<ColliderShape>(found == kColliderShapes.end() ? 0 : found - kColliderShapes.begin());
    };
    return out;
}

template <class C>
FieldSchema color_field() {
    return field<&C::color>("color", FieldType::color, "", {0.0f, 1.0f}, "Linear RGB");
}
template <class C>
FieldSchema shadows_field() {
    return field<&C::cast_shadows>("cast_shadows", FieldType::boolean, "", {}, "Whether it casts shadows");
}
template <class C>
FieldSchema range_field() {
    return field<&C::range>("range", FieldType::number, "m", {0.01f, 1e6f}, "Distance at which the light ends");
}
template <class C>
FieldSchema lumens_field() {
    return field<&C::lumens>("lumens", FieldType::number, "lm", {0.0f, 1e9f}, "Luminous flux");
}
template <class C>
FieldSchema radius_field() {
    return field<&C::source_radius>("source_radius", FieldType::number, "m", {0.0f, 1000.0f},
                                    "Radius of the emitter, for soft shadows");
}

// Flat values only: whether they are what the script declares is script.check's to say.
void check_script(const ComponentValue& value, std::string_view path, Errors& errors) {
    const Json& params = std::get<Script>(value).params;
    if (params.is_null()) return;
    const auto plain = [](const Json& v) {
        if (v.as_bool() || v.as_number()) return true;
        if (const std::string* text = v.as_string()) return text->size() <= kMaxStringBytes;
        const Json::Array* a = v.as_array();
        return a && a->size() == 3 && std::ranges::all_of(*a, [](const Json& x) { return x.as_number().has_value(); });
    };
    const Json::Object* object = params.as_object();
    if (!object || object->size() > 64 || !std::ranges::all_of(*object, [&](const auto& m) { return m.first.size() <= kMaxNameBytes && plain(m.second); })) {
        add_error(errors, {.code = ErrorCode::invalid_value, .message = "params is an object of at most 64 numbers, booleans, strings and [x,y,z]",
                           .path = join_path(path, "params")});
    }
}

// Every layer is one that can be painted.
void check_material(const ComponentValue& value, std::string_view path, Errors& errors) {
    const Material& m = std::get<Material>(value);
    const Json::Array* layers = m.layers.as_array();
    if (!layers) return;
    if (layers->size() > terrain::kMostLayers) add_error(errors, {.code = ErrorCode::limit_exceeded, .message = "a material has at most 8 layers", .path = join_path(path, "layers")});
    for (std::size_t i = 0; i < std::min(layers->size(), terrain::kMostLayers); ++i)
        if (auto made = terrain::parse_ground_layer((*layers)[i], index_path(join_path(path, "layers"), i)); !made)
            for (const Error& e : made.error()) add_error(errors, e);
}

// Every material and stroke is one that the terrain can be built from.
void check_terrain(const ComponentValue& value, std::string_view path, Errors& errors) {
    const Terrain& t = std::get<Terrain>(value);
    const auto take = [&](const auto& made) {
        if (!made)
            for (const Error& e : made.error()) add_error(errors, e);
        return static_cast<bool>(made);
    };
    const Json::Array none;
    const Json::Array& materials = t.materials.as_array() ? *t.materials.as_array() : none;
    const Json::Array& strokes = t.strokes.as_array() ? *t.strokes.as_array() : none;
    std::vector<terrain::Material> known;
    if (materials.size() > terrain::kMostMaterials) add_error(errors, {.code = ErrorCode::limit_exceeded, .message = "a terrain has at most 16 materials", .path = join_path(path, "materials")});
    for (std::size_t i = 0; i < std::min(materials.size(), terrain::kMostMaterials); ++i) {
        auto made = terrain::parse_material(materials[i], index_path(join_path(path, "materials"), i));
        if (take(made)) known.push_back(std::move(*made));
    }
    if (strokes.size() > terrain::kMostStrokes) add_error(errors, {.code = ErrorCode::limit_exceeded, .message = "a terrain has at most 4096 strokes", .path = join_path(path, "strokes")});
    if (errors.empty() && known.size() == materials.size()) {
        if (known.empty()) known.push_back({.name = "ground"});
        for (std::size_t i = 0; i < std::min(strokes.size(), terrain::kMostStrokes) && errors.empty(); ++i)
            take(terrain::parse_stroke(strokes[i], known, 0, index_path(join_path(path, "strokes"), i)));
        take(terrain::Field::check({.min = t.min, .max = t.max, .cell = t.cell}));
    }
}

// What is wrong with a slot of Animator.layers; empty: nothing.
std::string layer_fault(const Json& v) {
    const Json::Object* o = v.as_object();
    if (!o) return "a layer is an object; an empty one is {}";
    const auto text = [](const Json& j, std::size_t most) { return j.as_string() && j.as_string()->size() <= most; };
    const auto within = [](const Json& j, double low, double high) { return j.as_number() && *j.as_number() >= low && *j.as_number() <= high; };
    for (const auto& [key, j] : *o) {
        if (key == "clip") {
            if (!text(j, kMaxStringBytes)) return "clip is a reference such as models/knight.glb#animation/Attack";
        } else if (key == "from") {
            if (!text(j, 256)) return "from is the name of a joint";
        } else if (key == "weight") {
            if (!within(j, 0, 1)) return "weight is 0 to 1";
        } else if (key == "speed") {
            if (!within(j, -100, 100)) return "speed is -100 to 100";
        } else if (key == "time") {
            if (!within(j, 0, 1e5)) return "time is 0 to 100000 s";
        } else if (key == "blend_in" || key == "blend_out") {
            if (!within(j, 0, 60)) return key + " is 0 to 60 s";
        } else if (key == "restart") {
            if (!within(j, 0, 1e6)) return "restart is 0 to 1000000";
        } else if (key == "loop" || key == "additive") {
            if (!j.as_bool()) return key + " is true or false";
        } else if (key == "reference") {
            const Json *clip = j.find("clip"), *time = j.find("time");
            if (!j.as_object() || !clip || !text(*clip, kMaxStringBytes) || clip->as_string()->empty() || j.as_object()->size() != (time ? 2u : 1u) ||
                (time && !within(*time, 0, 1e5)))
                return "reference is {clip, time}: the pose that an additive clip is measured from";
        } else {
            return "a layer has no '" + key + "'; it has clip, from, weight, speed, loop, time, blend_in, blend_out, restart, additive and reference";
        }
    }
    const Json *clip = v.find("clip"), *additive = v.find("additive");
    if (additive && *additive->as_bool() && clip && !clip->as_string()->empty() && !v.find("reference"))
        return "an additive layer names its reference pose: reference {clip, time}";
    return {};
}

void check_animator(const ComponentValue& value, std::string_view path, Errors& errors) {
    if (const Json& layers = std::get<Animator>(value).layers; !layers.is_null()) {
        const std::string at = join_path(path, "layers");
        const Json::Array* a = layers.as_array();
        if (!a || a->size() > kAnimatorLayers) {
            errors.push_back({.code = ErrorCode::invalid_value, .message = std::format("layers is a list of at most {} slots", kAnimatorLayers), .path = at});
        } else {
            for (std::size_t i = 0; i < a->size(); ++i)
                if (const std::string fault = layer_fault((*a)[i]); !fault.empty())
                    errors.push_back({.code = ErrorCode::invalid_value, .message = fault, .path = index_path(at, i)});
        }
    }
    const Json& events = std::get<Animator>(value).events;
    if (events.is_null()) return;
    const auto event = [](const Json& v) {
        const Json::Object* o = v.as_object();
        if (!o || o->size() != 3) return false;
        const Json *clip = v.find("clip"), *time = v.find("time"), *name = v.find("name");
        if (!clip || !time || !name || !clip->as_string() || !name->as_string() || !time->as_number()) return false;
        return !clip->as_string()->empty() && clip->as_string()->size() <= kMaxStringBytes && !name->as_string()->empty() && name->as_string()->size() <= 64 &&
               *time->as_number() >= 0 && *time->as_number() <= 1e5;
    };
    const Json::Array* list = events.as_array();
    if (!list || list->size() > 64 || !std::ranges::all_of(*list, event)) {
        add_error(errors, {.code = ErrorCode::invalid_value,
                           .message = "events is a list of at most 64 {\"clip\": name or reference, \"time\": seconds into it, \"name\": 1 to 64 bytes}",
                           .path = join_path(path, "events")});
    }
}

void check_camera(const ComponentValue& value, std::string_view path, Errors& errors) {
    const auto& camera = std::get<Camera>(value);
    if (camera.far_plane <= camera.near_plane) {
        add_error(errors, {.code = ErrorCode::invalid_value,
                           .message = "far_plane must be greater than near_plane",
                           .path = join_path(path, "far_plane"),
                           .got = Json(camera.far_plane)});
    }
}

void check_spot(const ComponentValue& value, std::string_view path, Errors& errors) {
    const auto& light = std::get<SpotLight>(value);
    if (light.inner_angle > light.outer_angle) {
        add_error(errors, {.code = ErrorCode::invalid_value,
                           .message = "inner_angle must not exceed outer_angle",
                           .path = join_path(path, "inner_angle"),
                           .got = Json(light.inner_angle)});
    }
}

void check_name(const ComponentValue& value, std::string_view path, Errors& errors) {
    const std::string& name = std::get<Name>(value).value;
    const char* problem = nullptr;
    if (name.empty()) problem = "name must not be empty";
    else if (name.size() > kMaxNameBytes) problem = "name is longer than 255 bytes";
    else if (name.contains('/')) problem = "name must not contain '/'";
    else if (name == "." || name == "..") problem = "name must not be '.' or '..'";
    else {
        for (const char c : name) {
            const auto byte = static_cast<unsigned char>(c);
            if (byte < 0x20 || byte == 0x7F) problem = "name must not contain control characters";
        }
    }
    if (problem) {
        add_error(errors, {.code = ErrorCode::invalid_value,
                           .message = problem,
                           .path = join_path(path, "value"),
                           .got = summarize(Json(name))});
    }
}

std::vector<ComponentSchema> build_schemas() {
    using enum FieldType;
    std::vector<ComponentSchema> out;
    const auto add = [&](ComponentType type, std::string_view name, std::string_view doc,
                         std::vector<FieldSchema> fields,
                         void (*check)(const ComponentValue&, std::string_view, Errors&) = nullptr) {
        out.push_back({type, name, doc, std::move(fields), check});
    };

    add(ComponentType::name, "Name", "Path segment of the entity",
        {field<&Name::value>("value", string, "", {}, "Unique among siblings; no '/'")}, check_name);

    add(ComponentType::transform, "Transform", "Placement relative to the parent",
        {field<&Transform::position>("position", vec3, "m", {-kMaxCoordinate, kMaxCoordinate}, "Translation"),
         field<&Transform::rotation>("rotation", rotation, "", {}, "Unit quaternion [x,y,z,w]"),
         field<&Transform::scale>("scale", vec3, "", {-1e6f, 1e6f}, "Per-axis scale")});

    add(ComponentType::camera, "Camera", "A viewpoint looking along -Z",
        {projection_field(),
         field<&Camera::fov_y>("fov_y", number, "rad", {0.01f, 3.1f}, "Vertical field of view"),
         field<&Camera::ortho_height>("ortho_height", number, "m", {0.001f, 1e6f}, "Orthographic view height"),
         field<&Camera::near_plane>("near_plane", number, "m", {0.0001f, 1e6f}, "Near clip distance"),
         field<&Camera::far_plane>("far_plane", number, "m", {0.001f, 1e9f}, "Far clip distance"),
         field<&Camera::manual_exposure>("manual_exposure", boolean, "", {},
                                         "Keep exposure_ev100. Otherwise exposure follows the light"),
         field<&Camera::exposure_ev100>("exposure_ev100", number, "EV100", {-20.0f, 30.0f},
                                         "Used with manual_exposure: about 15 in sunlight, 5 in a lit room, 1 in a lit "
                                         "street at night"),
         field<&Camera::night_darkness>("night_darkness", number, "", {-1.0f, 1.0f},
                                         "How much darker than day automatic exposure shows night. 0: as bright as day, 1: a "
                                         "street under lamps by a stop, moonlight by three. -1: 1 in scenes with the sky of a "
                                         "sun, 0 in those without, such as a dungeon"),
         field<&Camera::active>("active", boolean, "", {}, "Preferred camera for rendering")},
        check_camera);

    add(ComponentType::mesh_renderer, "MeshRenderer", "Draws a mesh",
        {field<&MeshRenderer::mesh>("mesh", asset, "", {}, "Mesh asset reference"),
         field<&MeshRenderer::material>("material", asset, "", {}, "Material asset reference"),
         field<&MeshRenderer::visible>("visible", boolean, "", {}, "Whether it is there; false takes it out of the picture and the light"),
         field<&MeshRenderer::camera_visible>("camera_visible", boolean, "", {},
                                              "false: the camera looks through it, but it still blocks and reflects light, "
                                              "for the near walls and the roof of a room seen from outside"),
         field<&MeshRenderer::light_visible>("light_visible", boolean, "", {},
                                             "false: only the camera sees it. It casts no shadow, whatever cast_shadows says, "
                                             "gives and reflects no light, hides no sky and shows in no mirror, for rings under "
                                             "figures, outlines, ghosts, guides and grids. Light still falls on it"),
         field<&MeshRenderer::backdrop>("backdrop", boolean, "", {},
                                        "Drawn only where nothing else is, in place of the sky, as if infinitely far away: the mesh lies around "
                                        "the camera wherever that goes, so of its place only rotation and scale count, and the scale is not seen. For painted "
                                        "mountains and horizons. It is always drawn as Material.unlit, from both sides, and never cut off. The sky goes on "
                                        "lighting the scene and showing in mirrors, and exposure goes by the sky that is hidden; no light meets the backdrop. Its triangles are drawn "
                                        "in the order of the mesh, so put the farthest first; of several backdrops the largest is drawn first"),
         shadows_field<MeshRenderer>()});

    add(ComponentType::material, "Material", "Metallic-roughness surface parameters",
        {field<&Material::base_color>("base_color", color, "", {0.0f, 1.0f}, "Linear RGB albedo"),
         field<&Material::metallic>("metallic", number, "", {0.0f, 1.0f}, "0 dielectric, 1 metal"),
         field<&Material::roughness>("roughness", number, "", {0.0f, 1.0f}, "Perceptual roughness"),
         field<&Material::emissive_color>("emissive_color", color, "", {0.0f, 1.0f}, "Linear RGB"),
         field<&Material::emissive_nits>("emissive_nits", number, "cd/m2", {0.0f, 1e9f}, "Emitted luminance"),
         field<&Material::emissive_lights>("emissive_lights", boolean, "", {},
                                           "false: looks bright but lights nothing, for the glass of a lamp that has a "
                                           "light of its own"),
         field<&Material::opacity>("opacity", number, "", {0.0f, 1.0f}, "1 is opaque"),
         field<&Material::base_color_texture>("base_color_texture", asset, "", {},
                                              "Texture asset reference; multiplies base_color. asset:tiles is built in, for "
                                              "ground: tiles of 1 m in the world, whatever the mesh's size, so they slide "
                                              "over an object that moves; reflections show their mean colour, no joints"),
         field<&Material::normal_texture>("normal_texture", asset, "", {}, "Texture asset reference"),
         field<&Material::metallic_roughness_texture>("metallic_roughness_texture", asset, "", {},
                                                      "Texture asset reference, glTF channel layout"),
         field<&Material::emissive_texture>("emissive_texture", asset, "", {},
                                            "Texture asset reference; multiplies emissive_color"),
         alpha_mode_field(),
         field<&Material::alpha_cutoff>("alpha_cutoff", number, "", {0.0f, 1e6f},
                                        "In mask mode, alpha below this is not drawn"),
         field<&Material::double_sided>("double_sided", boolean, "", {}, "Draw and light back faces"),
         field<&Material::unlit>("unlit", boolean, "", {},
                                 "The picture shows base_color, times vertex colours and base_color_texture, as exactly that colour, day and "
                                 "night: no light, fog, exposure or tone curve changes it, only the camera's vignette. 1 is the screen's white at any "
                                 "exposure and nothing is brighter; a glow is for the mesh to draw, as with the alpha of its vertices. It does not bloom, and the "
                                 "exposure takes no notice of it. For maps, markers, signs and drawn backgrounds. alpha_mode, opacity and the "
                                 "alpha of vertices work as ever. Other surfaces meet it as matt, of its base_color: it casts shadows and "
                                 "reflects light, but gives none; MeshRenderer.light_visible false ends that too. Roughness, metallic, "
                                 "emissive, the normal texture, clear_depth and layers have no effect"),
         field<&Material::clear_depth>("clear_depth", number, "m", {0.0f, 1e4f},
                                       "Above 0 the surface is like water: it mirrors, and what lies below shows through, "
                                       "tinted by how much water is in between. The value is how far one sees into it, until "
                                       "2 % of the contrast is left: 0.5 in a murky pond, 5 in a lake, 30 in a clear sea. "
                                       "base_color is then the colour that deep water takes on; roughness, metallic, opacity "
                                       "and textures have no effect. Lay a flat mesh of its own over the ground below"),
         field<&Material::wave_height>("wave_height", number, "m", {0.0f, 100.0f},
                                       "With clear_depth: height of the waves, about 25 times as long as they are high: 0.01 "
                                       "in a basin, 0.05 on a pond, 0.3 on a lake. They move while the simulation runs"),
         field<&Material::foam>("foam", number, "", {0.0f, 1.0f},
                                "Only acts on water, that is with clear_depth above 0; on any other surface it does nothing. How "
                                "densely foam covers the water at the shore and around what stands in it, as far as it is less "
                                "deep than five times wave_height. 0 is none, 0.3 a soft rim, 1 is white"),
         field<&Material::layers>("layers", FieldType::list, "", {},
                                  "Ground of up to 8 kinds in one material, painted pixel by pixel with ragged borders, fine grain, rock bands and bumps: "
                                  "[{kind: grass|earth|rock|sand|snow}] is enough and looks right. Each may also set base_color and second_color (linear "
                                  "[r,g,b]; broad soft patches run between them), roughness, scale (metres across a patch), grain, strata, bump, patches (0 to 1), "
                                  "emissive_color, emissive_nits. How much of which a place is comes from the mesh's vertices: mesh.set layer_weights, one "
                                  "number per layer and vertex; without them it is all of the first layer. The pattern lies in the mesh's own coordinates, "
                                  "so it moves with the mesh, and pieces of one ground must share them: pieces placed by their transforms show seams. "
                                  "Vertex colours multiply. base_color, textures, metallic and opacity of the material are not used with layers. "
                                  "patches lays lighter and darker, warmer and cooler areas a few metres across over a layer, and small tufts where it "
                                  "has no bands, so that it looks less uniform and keeps its colour on average; grass and rock bring 0.8, the other kinds "
                                  "and a layer with only a base_color 0"),
         field<&Material::border>("border", number, "", {0.0f, 1.0f}, "With layers: how ragged their borders are, 0 straight along the weights"),
         field<&Material::flow>("flow", number, "m/s", {-100.0f, 100.0f},
                                "Only acts on water, that is with clear_depth above 0. How fast it flows. Level water runs towards "
                                "rising V of the mesh's texture coordinates, which so lead a river round its bends, and takes waves and "
                                "foam along. Where the mesh is steeper than 45 degrees water falls, however V runs, as a sheet of white "
                                "streaks. There this is the speed at the upper edge only: below it gravity makes it faster, by itself. "
                                "foam then says how white it is at its foot; any water that it falls into foams and ripples there. U has "
                                "to run from 0 to 1 across a sheet that falls. 0 is still, 0.3 a slow river, 1.5 a brook. Where V is the "
                                "same all over a mesh, level water stays still, and the scene's issues say so")},
        check_material);

    add(ComponentType::directional_light, "DirectionalLight", "Sun-like light along -Z",
        {field<&DirectionalLight::color>("color", FieldType::color, "", {0.0f, 1.0f},
                                         "Linear RGB. Leave it white for the sun: a computed sky takes it as the colour above the "
                                         "air, which already reddens sunlight, and a tint colours the sky as well"),
         field<&DirectionalLight::lux>("lux", number, "lx", {0.0f, 1e7f},
                                       "Illuminance on a facing surface; the sun has about 100000. Where the sky is computed (no "
                                       "SkyLight.nits), the strongest light is its sun, and lux is what it "
                                       "delivers to the ground from overhead, 82 % of what it has above the air: lower down the "
                                       "air dims and reddens it, to nothing as it sets"),
         field<&DirectionalLight::angular_diameter>("angular_diameter", number, "rad", {0.0f, kPi},
                                                    "Apparent size, for soft shadows"),
         shadows_field<DirectionalLight>(),
         field<&DirectionalLight::cloud_shadow_strength>("cloud_shadow_strength", number, "", {0.0f, 1.0f},
                                                         "How much of this light drifting clouds take where they are; 0: no cloud shadows. They "
                                                         "cover the share of the ground that SkyLight.cloud_cover says (0.16 without a SkyLight), so "
                                                         "the ground gets on average 1 - cloud_shadow_strength * cloud_cover of the light. Skylight and "
                                                         "the sun's disk stay as they are"),
         field<&DirectionalLight::cloud_shadow_size>("cloud_shadow_size", number, "m", {1.0f, 1e4f},
                                                     "The width of a patch of cloud shadow; 20 suits a board of 20 to 50 m. They drift with the "
                                                     "sky's wind, a width in 84 s, and repeat every ten widths")});

    add(ComponentType::point_light, "PointLight", "Light emitting in all directions",
        {color_field<PointLight>(), lumens_field<PointLight>(), range_field<PointLight>(),
         radius_field<PointLight>(), shadows_field<PointLight>(),
         field<&PointLight::pattern>("pattern", asset, "", {},
                                     "A picture that the lamp throws, such as a lantern's cut-outs: its RGB times color says what "
                                     "gets through, and lumens count without it. It lies round the lamp as a map of the world: the "
                                     "middle looks along -Z, the top row up (+Y), and it turns with the entity. RectLight and "
                                     "DirectionalLight have no pattern. 1024x512 is plenty")});

    add(ComponentType::spot_light, "SpotLight", "Cone of light along -Z",
        {color_field<SpotLight>(),
         field<&SpotLight::lumens>("lumens", number, "lm", {0.0f, 1e9f},
                                   "Flux emitted by the cone: peak candela = lumens / (2 pi (1 - (cos inner_angle + "
                                   "cos outer_angle) / 2))"),
         range_field<SpotLight>(), radius_field<SpotLight>(),
         field<&SpotLight::inner_angle>("inner_angle", number, "rad", {0.0f, 1.55f}, "Full-intensity half-angle"),
         field<&SpotLight::outer_angle>("outer_angle", number, "rad", {0.001f, 1.55f}, "Cutoff half-angle"),
         shadows_field<SpotLight>(),
         field<&SpotLight::pattern>("pattern", asset, "", {},
                                    "A picture that the lamp throws, such as a window's bars: its RGB times color says what gets "
                                    "through, and lumens count without it. It fills the square round the cone, as seen from the "
                                    "lamp: right is +X, up +Y, and it turns with the entity. RectLight and DirectionalLight have "
                                    "no pattern. 512x512 is plenty for a window")},
        check_spot);

    add(ComponentType::rect_light, "RectLight", "Rectangular area light",
        {color_field<RectLight>(),
         field<&RectLight::nits>("nits", number, "cd/m2", {0.0f, 1e9f}, "Surface luminance"),
         field<&RectLight::width>("width", number, "m", {0.001f, 1e4f}, "Size along local X"),
         field<&RectLight::height>("height", number, "m", {0.001f, 1e4f}, "Size along local Y"),
         range_field<RectLight>(),
         field<&RectLight::two_sided>("two_sided", boolean, "", {}, "Emit from both faces"),
         shadows_field<RectLight>()});

    add(ComponentType::sky_light, "SkyLight", "Light from the surrounding environment. A computed sky has a light blue haze near the ground by default, from 15 m from the camera on and whole from 75 m: "
        "far things fade in it, and it lies where the scene has no ground. A HeightFog replaces it; one with density 0 removes it",
        {color_field<SkyLight>(),
         field<&SkyLight::intensity>("intensity", number, "", {0.0f, 1e6f}, "Factor on the light of the sky, computed or uniform; 0 turns it off"),
         field<&SkyLight::nits>("nits", number, "cd/m2", {0.0f, 1e9f},
                                "0: the computed sky that the strongest DirectionalLight makes, which is there without a "
                                "SkyLight too. More: a uniform sky of this luminance in its place"),
         field<&SkyLight::environment>("environment", asset, "", {}, "Environment map asset reference"),
         field<&SkyLight::yaw>("yaw", number, "rad", {-2 * kPi, 2 * kPi}, "Rotation about +Y"),
         field<&SkyLight::visual_range>("visual_range", number, "m", {5000.0f, 300000.0f},
                                        "How clear the air of the computed sky is: the distance at which 2 % of the contrast is left near the ground. "
                                        "20000 in haze, 54000 on a slightly hazy day, 215000, the default, in very clear air, 285000 and more without any haze. Less makes the sky "
                                        "whiter, shadows brighter and a low sun weaker; for fog near the ground add a HeightFog"),
         field<&SkyLight::cloud_cover>("cloud_cover", number, "", {0.0f, 1.0f},
                                       "The share of the computed sky that clouds cover: 0 none, 0.16, the default, scattered heaps, 0.5 half of it, 1 all. They drift with the "
                                       "simulation, light the scene as a part of the sky and are seen in reflections; for their shadows on the ground see DirectionalLight.cloud_shadow_strength"),
         field<&SkyLight::diffuse>("diffuse", number, "", {0.0f, 4.0f},
                                   "How much of the light of the visible computed sky falls on matte surfaces, so how bright shadows are by day. 1, the default, is what the visible "
                                   "sky really gives; less makes shadows deeper than that. Mirrors, water and gloss always show the sky as the eye sees it. "
                                   "A uniform sky (nits) always gives all of its light")});

    add(ComponentType::height_fog, "HeightFog", "Fog or haze over the whole scene, densest at the height of its entity and below. The sun and the sky light it; lamps do not yet, and nothing casts shadows into it. "
        "It replaces the light blue haze near the ground that a computed sky has by default, from 15 m from the camera on; density 0 removes that haze and adds nothing",
        {color_field<HeightFog>(),
         field<&HeightFog::visual_range>("visual_range", number, "m", {1.0f, 1e6f},
                                         "Distance at which 2 % of the contrast is left, at the height of the entity: 20000 on a clear day, 5000 in haze, below 1000 in fog"),
         field<&HeightFog::falloff>("falloff", number, "m", {1.0f, 1e6f}, "Height above the entity over which the density falls to 37 %"),
         field<&HeightFog::start>("start", number, "m", {0.0f, 1e6f}, "What is nearer to the camera stays clear, so that rooms do; 0 for thick fog"),
         field<&HeightFog::density>("density", number, "", {0.0f, 1000.0f}, "Factor on the density that visual_range gives. 0: no fog, and none of the haze that a computed sky has by default; the clear air of the sky before distant things stays, see aerial_perspective")});

    add(ComponentType::fog_volume, "FogVolume", "Haze in a room or mist over water: fills a box or a ball as large as the entity's scale. The sun, lamps with their shadows, and in radiance mode the light around "
        "light it. Reflections and bounced light do not have it. At most 32 are drawn at once",
        {fog_shape_field(),
         color_field<FogVolume>(),
         field<&FogVolume::visual_range>("visual_range", number, "m", {0.05f, 1e6f}, "How far one sees in it, until 2 % of the contrast is left: 40 is light haze in a hall, 10 heavy, 2 the spray of a waterfall"),
         field<&FogVolume::softness>("softness", number, "", {0.0f, 1.0f}, "How much of the way from its surface to its middle it takes to reach its density. 0: a sharp edge"),
         field<&FogVolume::noise>("noise", number, "", {0.0f, 1.0f}, "0: even, 1: torn into puffs. It is as dense as without on average"),
         field<&FogVolume::noise_size>("noise_size", number, "m", {0.01f, 1e4f}, "Size of the largest puffs"),
         field<&FogVolume::wind>("wind", vec3, "m/s", {-1000.0f, 1000.0f}, "How the puffs drift, in the world, while the simulation runs. The volume stays")});

    add(ComponentType::particles, "Particles", "Many small things that come out of the entity while the simulation runs: embers over a torch, drops, dust, leaves. They go with the entity, "
        "its scale does not change them, and without a simulation they stand still as if they had always run. They light nothing, cast no shadow, and mirrors do not show them. "
        "A scene has at most 16384 at once, counted as rate times lifetime",
        {field<&Particles::rate>("rate", number, "1/s", {0.0f, 20000.0f}, "How many are born per second. Another rate deals all of them anew"),
         field<&Particles::lifetime>("lifetime", number, "s", {0.01f, 600.0f}, "Each lives 0.7 to 1.3 times this"),
         field<&Particles::area>("area", vec3, "m", {0.0f, 1e4f}, "Size of the box around the entity in which they start"),
         field<&Particles::velocity>("velocity", vec3, "m/s", {-1000.0f, 1000.0f}, "With which they start, in the entity's space"),
         field<&Particles::spread>("spread", number, "rad", {0.0f, kPi}, "The most that one starts off that way: {\"deg\":20}; {\"deg\":180} is all around"),
         field<&Particles::gravity>("gravity", number, "", {-10.0f, 10.0f}, "1 falls as everything does, below 0 rises"),
         field<&Particles::turbulence>("turbulence", number, "m/s", {0.0f, 100.0f}, "How fast they flutter to and fro"),
         field<&Particles::size>("size", number, "m", {0.0001f, 100.0f}, "Across, at birth. Each shrinks to 0 over its life"),
         field<&Particles::color>("color", color, "", {0.0f, 1.0f}, "Linear RGB of its light, or of its surface with emissive_nits 0"),
         field<&Particles::emissive_nits>("emissive_nits", number, "cd/m2", {0.0f, 1e9f}, "How bright they glow. 0: they are matt, and lamps, sun and the light around them light them"),
         field<&Particles::stretch>("stretch", number, "s", {0.0f, 1.0f}, "Each is drawn as long as the way it goes in this time, and as much fainter, as on a photograph exposed that long")});

    add(ComponentType::collider, "Collider", "Makes the entity solid, or with sensor a region that reports what is in it. Sizes are multiplied by the entity's scale, so the defaults fit the built-in meshes",
        {collider_shape_field(),
         field<&Collider::size>("size", vec3, "m", {0.0f, 1e5f}, "box: full extent"),
         field<&Collider::radius>("radius", number, "m", {0.01f, 1e4f}, "sphere and capsule"),
         field<&Collider::height>("height", number, "m", {0.01f, 1e4f}, "capsule: from end to end, along Y"),
         field<&Collider::offset>("offset", vec3, "m", {-1e5f, 1e5f}, "Of the shape from the entity"),
         field<&Collider::friction>("friction", number, "", {0.0f, 2.0f}, "0 slides like ice"),
         field<&Collider::restitution>("restitution", number, "", {0.0f, 1.0f}, "How much it bounces"),
         field<&Collider::sensor>("sensor", boolean, "", {}, "Nothing bumps into it"),
         field<&Collider::mesh>("mesh", asset, "", {}, "shape mesh: the mesh; empty: the MeshRenderer's"),
         field<&Collider::layer>("layer", string, "", {}, "Physics layer; empty: default"),
         field<&Collider::mask>("mask", string, "", {}, "Names of the layers it meets, separated by spaces; empty: all. Two meet if each mask has the other's layer")});

    add(ComponentType::rigid_body, "RigidBody", "Lets an entity with a Collider move: fall and be pushed, or with kinematic follow its Transform and push",
        {field<&RigidBody::mass>("mass", number, "kg", {0.001f, 1e6f}, "Weight"),
         field<&RigidBody::kinematic>("kinematic", boolean, "", {}, "Moved only by its Transform: a door, a lift"),
         field<&RigidBody::gravity_scale>("gravity_scale", number, "", {-10.0f, 10.0f}, "1 falls as everything does"),
         field<&RigidBody::linear_damping>("linear_damping", number, "", {0.0f, 1.0f}, "Slows movement"),
         field<&RigidBody::angular_damping>("angular_damping", number, "", {0.0f, 1.0f}, "Slows turning"),
         field<&RigidBody::continuous>("continuous", boolean, "", {}, "Looks along its way, so that a fast small thing does not pass through walls")});

    add(ComponentType::character_controller, "CharacterController", "An upright capsule that walks and jumps, centred on the entity; sim.move says where to. The entity's scale does not change it",
        {field<&CharacterController::radius>("radius", number, "m", {0.05f, 10.0f}, "Of the capsule"),
         field<&CharacterController::height>("height", number, "m", {0.1f, 20.0f}, "From end to end"),
         field<&CharacterController::speed>("speed", number, "m/s", {0.0f, 100.0f}, "At most"),
         field<&CharacterController::jump_speed>("jump_speed", number, "m/s", {0.0f, 100.0f}, "Upwards at the start of a jump"),
         field<&CharacterController::step_height>("step_height", number, "m", {0.0f, 2.0f}, "What it climbs without jumping"),
         field<&CharacterController::max_slope>("max_slope", number, "rad", {0.0f, 1.5f}, "Steepest ground it stands on"),
         field<&CharacterController::push_force>("push_force", number, "N", {0.0f, 1e5f}, "Against dynamic bodies"),
         field<&CharacterController::layer>("layer", string, "", {}, "Physics layer; empty: default"),
         field<&CharacterController::mask>("mask", string, "", {}, "Layers it meets; empty: all")});

    add(ComponentType::animator, "Animator", "Plays the clips of an imported model on the skinned meshes and Sockets below the entity while the simulation runs. "
        "Set clip to change over smoothly; the engine never writes this component",
        {field<&Animator::clip>("clip", asset, "", {}, "models/knight.glb#animation/Idle, also from another file whose joints have the same names; empty: the pose in the file"),
         field<&Animator::speed>("speed", number, "", {-100.0f, 100.0f}, "1 as authored, 0 stands still, below 0 backwards"),
         field<&Animator::loop>("loop", boolean, "", {}, "false: it plays once and stays at the end"),
         field<&Animator::time>("time", number, "s", {0.0f, 1e5f}, "Where in the clip it starts, and what is shown without a simulation. Setting it anew jumps there"),
         field<&Animator::blend_time>("blend_time", number, "s", {0.0f, 60.0f}, "How long going over from the clip before takes"),
         field<&Animator::restart>("restart", number, "", {0.0f, 1e6f}, "Another number than before plays the clip again from time, within blend_time. The number itself means nothing. animator.play counts it"),
         field<&Animator::events>("events", FieldType::list, "", {}, "[{clip, time, name}]: the script of this entity hears on_message(name) each time the clip it names passes that second"),
         field<&Animator::layers>("layers", FieldType::list, "", {}, "Up to 4 slots over the clip, in order: [{clip, from, weight, speed, loop, time, blend_in, blend_out, restart, additive, "
                                  "reference: {clip, time}}]. from: a joint; it and all below are moved. {} is an empty slot. animator.play with layer writes it")},
        check_animator);

    add(ComponentType::socket, "Socket", "Goes with a joint of the nearest Animator above, which sets this entity's Transform. Put what a figure holds or wears below it",
        {field<&Socket::joint>("joint", string, "", {}, "Name of the joint, such as handslot.r")});

    add(ComponentType::audio_source, "AudioSource", "Plays a sound while the simulation runs, from where the entity is",
        {field<&AudioSource::clip>("clip", string, "", {}, "Project path of a wav, mp3, flac or ogg file, or built in: asset:step, hit, door, coin, click, whoosh, explosion, fire"),
         field<&AudioSource::volume>("volume", number, "", {0.0f, 4.0f}, "1: as in the file"),
         field<&AudioSource::pitch>("pitch", number, "", {0.25f, 4.0f}, "Also the speed"),
         field<&AudioSource::loop>("loop", boolean, "", {}, "Over and over, without a gap"),
         field<&AudioSource::autoplay>("autoplay", boolean, "", {}, "Starts when the run first sees it"),
         field<&AudioSource::spatial>("spatial", boolean, "", {}, "Heard from its place; false: the same everywhere, as music"),
         field<&AudioSource::min_distance>("min_distance", number, "m", {0.01f, 1e5f}, "Full volume up to here, then it falls by the inverse law"),
         field<&AudioSource::max_distance>("max_distance", number, "m", {0.01f, 1e5f}, "Silent from here on; it fades over the last fifth"),
         field<&AudioSource::restart>("restart", number, "", {0.0f, 1e6f}, "Another number than before plays the clip again from its start. The number itself means nothing")});

    add(ComponentType::audio_listener, "AudioListener", "The sounds are heard from here; without one, from the camera. Of several, the one with the lowest ID", {});

    add(ComponentType::script, "Script", "Game logic: a TypeScript file of the project, run while the simulation runs",
        {field<&Script::file>("file", string, "", {}, "Path within the project, e.g. scripts/door.ts"),
         field<&Script::params>("params", FieldType::json, "", {}, "Values for the parameters the script declares; those left out keep their defaults")},
        check_script);

    add(ComponentType::terrain, "Terrain", "Voxel ground with caves and overhangs, made from a list of strokes; terrain.add appends to it",
        {field<&Terrain::min>("min", FieldType::vec3, "m", {}, "Lowest corner of its bounds, from the entity's position"),
         field<&Terrain::max>("max", FieldType::vec3, "m", {}, "Highest corner"),
         field<&Terrain::cell>("cell", number, "m", {0.25f, 2.0f}, "Distance between samples; 0.5 shows things of 1 m and more"),
         field<&Terrain::seed>("seed", number, "", {0.0f, 1e6f}, "Another number: other noise on rough strokes and other mottling"),
         field<&Terrain::materials>("materials", FieldType::list, "", {}, "[{name, color: [r,g,b], color2?, roughness?, emissive?, kind?, scale?, grain?, strata?, bump?, patches?}], at most 16. kind (grass, earth, rock, sand or snow) paints it pixel by pixel as Material.layers does, and brings colours of its own; so do scale, grain, strata, bump and patches"),
         field<&Terrain::strokes>("strokes", FieldType::list, "", {}, "[{op: add|subtract|smooth|paint|flatten|erase, shape: {kind: ground|box|sphere|path|hill|prism|trench, ...}, material?, blend?, rough?, seed?, strength?, tag?}], applied in order"),
         field<&Terrain::collide>("collide", boolean, "", {}, "false: it is only seen"),
         field<&Terrain::layer>("layer", string, "", {}, "Collision layer")},
        check_terrain);

    return out;
}

const std::vector<ComponentSchema>& schemas() {
    static const std::vector<ComponentSchema> instance = build_schemas();
    return instance;
}

std::string_view type_name(FieldType type) {
    switch (type) {
        case FieldType::boolean: return "boolean";
        case FieldType::number: return "number";
        case FieldType::string: return "string";
        case FieldType::asset: return "asset";
        case FieldType::enumeration: return "enum";
        case FieldType::vec3: return "vec3";
        case FieldType::color: return "color";
        case FieldType::rotation: return "rotation";
        case FieldType::json: return "object";
        case FieldType::list: return "array";
    }
    return "unknown";
}

Json field_to_json(const FieldValue& value) {
    if (const auto* v = std::get_if<bool>(&value)) return Json(*v);
    if (const auto* v = std::get_if<float>(&value)) return Json(*v);
    if (const auto* v = std::get_if<std::string>(&value)) return Json(*v);
    if (const auto* v = std::get_if<Vec3>(&value)) return Json(Json::Array{v->x, v->y, v->z});
    if (const auto* v = std::get_if<Json>(&value)) return v->is_null() ? Json::make_object() : *v;
    const Quat& q = std::get<Quat>(value);
    return Json(Json::Array{q.x, q.y, q.z, q.w});
}

bool valid_utf8(std::string_view text) {
    std::size_t i = 0;
    while (i < text.size()) {
        const auto lead = static_cast<unsigned char>(text[i]);
        std::size_t length = 0;
        std::uint32_t code = 0;
        std::uint32_t lowest = 0;
        if (lead < 0x80) { ++i; continue; }
        if ((lead & 0xE0) == 0xC0) { length = 2; code = lead & 0x1Fu; lowest = 0x80; }
        else if ((lead & 0xF0) == 0xE0) { length = 3; code = lead & 0x0Fu; lowest = 0x800; }
        else if ((lead & 0xF8) == 0xF0) { length = 4; code = lead & 0x07u; lowest = 0x10000; }
        else return false;
        if (length > text.size() - i) return false;
        for (std::size_t k = 1; k < length; ++k) {
            const auto byte = static_cast<unsigned char>(text[i + k]);
            if ((byte & 0xC0) != 0x80) return false;
            code = (code << 6) | (byte & 0x3Fu);
        }
        if (code < lowest || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF)) return false;
        i += length;
    }
    return true;
}

std::string range_text(const FieldSchema& f) {
    if (f.min && f.max) return std::format("between {} and {}", *f.min, *f.max);
    if (f.min) return std::format("at least {}", *f.min);
    if (f.max) return std::format("at most {}", *f.max);
    return "finite";
}

bool in_range(const FieldSchema& f, float v) {
    return std::isfinite(v) && !(f.min && v < *f.min) && !(f.max && v > *f.max);
}

void validate_field(const FieldSchema& f, const FieldValue& value, std::string_view path, Errors& errors) {
    const auto report = [&](std::string message, std::string hint = {}) {
        add_error(errors, {.code = ErrorCode::invalid_value,
                           .message = std::move(message),
                           .path = join_path(path, f.name),
                           .got = summarize(field_to_json(value)),
                           .hint = std::move(hint)});
    };
    if (const auto* v = std::get_if<float>(&value)) {
        if (!in_range(f, *v)) report(std::format("{} must be {}", f.name, range_text(f)));
    } else if (const auto* v3 = std::get_if<Vec3>(&value)) {
        if (!in_range(f, v3->x) || !in_range(f, v3->y) || !in_range(f, v3->z)) {
            report(std::format("every element of {} must be {}", f.name, range_text(f)));
        }
    } else if (const auto* q = std::get_if<Quat>(&value)) {
        const float length = q->x * q->x + q->y * q->y + q->z * q->z + q->w * q->w;
        if (!std::isfinite(length) || length < 1e-12f) report("rotation must be a finite, non-zero quaternion");
    } else if (const auto* s = std::get_if<std::string>(&value)) {
        if (f.type == FieldType::enumeration) {
            bool known = false;
            for (const std::string_view option : f.enum_values) known = known || option == *s;
            if (!known) {
                std::string options;
                for (const std::string_view option : f.enum_values) {
                    if (!options.empty()) options += ", ";
                    options += option;
                }
                report(std::format("{} is not a known value", f.name), "One of: " + options);
            }
        } else if (s->size() > kMaxStringBytes) {
            report(std::format("{} is longer than {} bytes", f.name, kMaxStringBytes));
        } else if (s->contains('\0') || !valid_utf8(*s)) {
            report(std::format("{} must be UTF-8 text without NUL", f.name));
        }
    }
}

// JSON number to float, refusing values a float cannot hold.
std::optional<float> to_float(const Json& json) {
    const auto number = json.as_number();
    if (!number || !std::isfinite(*number) || std::fabs(*number) > static_cast<double>(FLT_MAX)) return std::nullopt;
    return static_cast<float>(*number);
}

template <std::size_t N>
std::optional<std::array<float, N>> to_floats(const Json& json) {
    const Json::Array* array = json.as_array();
    if (!array || array->size() != N) return std::nullopt;
    std::array<float, N> out{};
    for (std::size_t i = 0; i < N; ++i) {
        const auto v = to_float((*array)[i]);
        if (!v) return std::nullopt;
        out[i] = *v;
    }
    return out;
}

// {"deg": x} or {"rad": x} with no other key; returns the value and the factor to radians.
std::optional<std::pair<const Json*, float>> angle_wrapper(const Json& json) {
    const Json::Object* object = json.as_object();
    if (!object || object->size() != 1) return std::nullopt;
    const auto& [key, value] = object->front();
    if (key == "rad") return std::pair{&value, 1.0f};
    if (key == "deg") return std::pair{&value, kPi / 180.0f};
    return std::nullopt;
}

std::optional<Vec3> srgb_to_linear(const Json& json) {
    const Json::Object* object = json.as_object();
    if (!object || object->size() != 1 || object->front().first != "srgb") return std::nullopt;
    const std::string* text = object->front().second.as_string();
    if (!text || text->size() != 7 || (*text)[0] != '#') return std::nullopt;
    std::array<float, 3> out{};
    for (std::size_t i = 0; i < 3; ++i) {
        int byte = 0;
        for (const char c : std::string_view(*text).substr(1 + i * 2, 2)) {
            if (c >= '0' && c <= '9') byte = byte * 16 + (c - '0');
            else if (c >= 'a' && c <= 'f') byte = byte * 16 + (c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') byte = byte * 16 + (c - 'A' + 10);
            else return std::nullopt;
        }
        const float s = static_cast<float>(byte) / 255.0f;
        out[i] = s <= 0.04045f ? s / 12.92f : std::pow((s + 0.055f) / 1.055f, 2.4f);
    }
    return Vec3{out[0], out[1], out[2]};
}

// Converts by type only; ranges are checked afterwards on the stored value.
std::optional<FieldValue> field_from_json(const FieldSchema& f, const Json& json) {
    switch (f.type) {
        case FieldType::boolean:
            if (const auto v = json.as_bool()) return FieldValue(*v);
            return std::nullopt;
        case FieldType::number: {
            if (f.unit == "rad") {
                if (const auto wrapped = angle_wrapper(json)) {
                    if (const auto v = to_float(*wrapped->first)) return FieldValue(*v * wrapped->second);
                    return std::nullopt;
                }
            }
            if (const auto v = to_float(json)) return FieldValue(*v);
            return std::nullopt;
        }
        case FieldType::json:
            if (json.as_object()) return FieldValue(json);
            return std::nullopt;
        case FieldType::list:
            if (json.as_array()) return FieldValue(json);
            return std::nullopt;
        case FieldType::string:
        case FieldType::asset:
        case FieldType::enumeration:
            if (const std::string* v = json.as_string()) return FieldValue(*v);
            return std::nullopt;
        case FieldType::vec3:
            if (const auto v = to_floats<3>(json)) return FieldValue(Vec3{(*v)[0], (*v)[1], (*v)[2]});
            return std::nullopt;
        case FieldType::color:
            if (const auto v = to_floats<3>(json)) return FieldValue(Vec3{(*v)[0], (*v)[1], (*v)[2]});
            if (const auto v = srgb_to_linear(json)) return FieldValue(*v);
            return std::nullopt;
        case FieldType::rotation: {
            if (const auto v = to_floats<4>(json)) return FieldValue(Quat{(*v)[0], (*v)[1], (*v)[2], (*v)[3]});
            if (const auto wrapped = angle_wrapper(json)) {
                if (const auto v = to_floats<3>(*wrapped->first)) {
                    const float k = wrapped->second;
                    return FieldValue(quat_from_euler((*v)[0] * k, (*v)[1] * k, (*v)[2] * k));
                }
            }
            return std::nullopt;
        }
    }
    return std::nullopt;
}

std::string_view expected_form(const FieldSchema& f) {
    switch (f.type) {
        case FieldType::boolean: return "true or false";
        case FieldType::number: return f.unit == "rad" ? "a number, {\"deg\":n} or {\"rad\":n}" : "a number";
        case FieldType::string:
        case FieldType::asset:
        case FieldType::enumeration: return "a string";
        case FieldType::vec3: return "[x,y,z]";
        case FieldType::color: return "[r,g,b] or {\"srgb\":\"#rrggbb\"}";
        case FieldType::rotation: return "[x,y,z,w], {\"deg\":[x,y,z]} or {\"rad\":[x,y,z]}";
        case FieldType::json: return "an object";
        case FieldType::list: return "a list";
    }
    return "another type";
}

template <std::size_t... I>
ComponentValue make_default(std::size_t index, std::index_sequence<I...>) {
    using Make = ComponentValue (*)();
    static constexpr std::array<Make, sizeof...(I)> table{
        +[]() -> ComponentValue { return std::variant_alternative_t<I, ComponentValue>{}; }...};
    return table[index]();
}

// The fields of default_component(), by component and field. Not FieldSchema::default_value, which says the same and is written down a
// second time for the enumerations.
const std::vector<std::vector<FieldValue>>& defaults() {
    static const std::vector<std::vector<FieldValue>> instance = [] {
        std::vector<std::vector<FieldValue>> out;
        for (const ComponentSchema& schema : schemas()) {
            const ComponentValue value = default_component(schema.type);
            std::vector<FieldValue>& fields = out.emplace_back();
            for (const FieldSchema& f : schema.fields) fields.push_back(f.get(value));
        }
        return out;
    }();
    return instance;
}

bool same_bits(float a, float b) { return std::bit_cast<std::uint32_t>(a) == std::bit_cast<std::uint32_t>(b); }

// To the bit: -0 is not the default 0, and has to come back as -0.
bool same_value(const FieldValue& a, const FieldValue& b) {
    if (a.index() != b.index()) return false;
    if (const auto* v = std::get_if<float>(&a)) return same_bits(*v, std::get<float>(b));
    if (const auto* v = std::get_if<Vec3>(&a)) {
        const Vec3& w = std::get<Vec3>(b);
        return same_bits(v->x, w.x) && same_bits(v->y, w.y) && same_bits(v->z, w.z);
    }
    if (const auto* v = std::get_if<Quat>(&a)) {
        const Quat& w = std::get<Quat>(b);
        return same_bits(v->x, w.x) && same_bits(v->y, w.y) && same_bits(v->z, w.z) && same_bits(v->w, w.w);
    }
    // The defaults of these are empty, so no number is compared here.
    if (std::holds_alternative<Json>(a)) return field_to_json(a) == field_to_json(b);
    return a == b;
}

}  // namespace

std::span<const ComponentSchema> component_schemas() { return schemas(); }

const ComponentSchema& schema_of(ComponentType type) { return schemas().at(static_cast<std::size_t>(type)); }

const ComponentSchema* find_component(std::string_view name) {
    for (const ComponentSchema& schema : schemas()) {
        if (schema.name == name) return &schema;
    }
    return nullptr;
}

ComponentValue default_component(ComponentType type) {
    return make_default(static_cast<std::size_t>(type), std::make_index_sequence<kComponentTypeCount>{});
}

void validate_component(const ComponentValue& value, std::string_view path, Errors& errors) {
    const ComponentSchema& schema = schema_of(type_of(value));
    const std::size_t before = errors.size();
    for (const FieldSchema& f : schema.fields) validate_field(f, f.get(value), path, errors);
    if (schema.check && errors.size() == before) schema.check(value, path, errors);
}

void canonicalize_component(ComponentValue& value) {
    auto* transform = std::get_if<Transform>(&value);
    if (!transform) return;
    Quat& q = transform->rotation;
    const float squared = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
    // The tolerance makes this idempotent, so loading a saved scene changes nothing.
    if (std::fabs(squared - 1.0f) <= 1e-5f) return;
    const float length = std::sqrt(squared);
    q = {q.x / length, q.y / length, q.z / length, q.w / length};
}

Json component_to_json(const ComponentValue& value, Fields which) {
    const ComponentSchema& schema = schema_of(type_of(value));
    const std::vector<FieldValue>& standard = defaults()[value.index()];
    Json::Object out;
    if (which == Fields::all) out.reserve(schema.fields.size());
    for (std::size_t i = 0; i < schema.fields.size(); ++i) {
        const FieldSchema& f = schema.fields[i];
        const FieldValue field = f.get(value);
        if (which == Fields::not_default && same_value(field, standard[i])) continue;
        out.emplace_back(std::string(f.name), field_to_json(field));
    }
    return Json(std::move(out));
}

Result<ComponentValue> component_from_json(ComponentValue base, const Json& json, std::string_view path) {
    const ComponentSchema& schema = schema_of(type_of(base));
    const Json::Object* object = json.as_object();
    if (!object) {
        return fail({.code = ErrorCode::invalid_value,
                     .message = std::format("{} must be an object", schema.name),
                     .path = std::string(path),
                     .got = summarize(json)});
    }
    Errors errors;
    for (const auto& [key, item] : *object) {
        const FieldSchema* match = nullptr;
        for (const FieldSchema& f : schema.fields) {
            if (f.name == key) match = &f;
        }
        if (errors.size() >= kMaxErrors) break;
        if (!match) {
            std::string names;
            for (const FieldSchema& f : schema.fields) {
                if (!names.empty()) names += ", ";
                names += f.name;
            }
            add_error(errors, {.code = ErrorCode::invalid_value,
                               .message = std::format("{} has no such field", schema.name),
                               .path = join_path(path, key),
                               .hint = "Fields: " + names});
            continue;
        }
        const auto value = field_from_json(*match, item);
        if (!value) {
            add_error(errors, {.code = ErrorCode::invalid_value,
                               .message = std::format("{} has the wrong form", match->name),
                               .path = join_path(path, key),
                               .got = summarize(item),
                               .hint = std::format("Expected {}", expected_form(*match))});
            continue;
        }
        // Checked here so that values an enum or a range cannot hold are reported as given.
        const std::size_t before = errors.size();
        validate_field(*match, *value, path, errors);
        if (errors.size() == before) match->set(base, *value);
    }
    if (errors.empty()) validate_component(base, path, errors);
    if (!errors.empty()) return fail(std::move(errors));
    canonicalize_component(base);
    return base;
}

Json describe_component(ComponentType type) {
    const ComponentSchema& schema = schema_of(type);
    Json fields = Json::make_array();
    for (const FieldSchema& f : schema.fields) {
        Json out = Json::make_object();
        out.set("name", f.name).set("type", type_name(f.type));
        if (!f.unit.empty()) out.set("unit", f.unit);
        if (f.min) out.set("min", *f.min);
        if (f.max) out.set("max", *f.max);
        out.set("default", field_to_json(f.default_value));
        if (!f.enum_values.empty()) {
            Json values = Json::make_array();
            for (const std::string_view v : f.enum_values) values.push(v);
            out.set("values", std::move(values));
        }
        out.set("doc", f.doc);
        fields.push(std::move(out));
    }
    Json out = Json::make_object();
    out.set("name", schema.name).set("doc", schema.doc).set("fields", std::move(fields));
    return out;
}

Json describe_components() {
    Json out = Json::make_array();
    for (const ComponentSchema& schema : schemas()) out.push(describe_component(schema.type));
    return out;
}

AnimatorLayer animator_layer(const Animator& a, std::size_t index) {
    AnimatorLayer out;
    const Json::Array* all = a.layers.as_array();
    if (!all || index >= all->size()) return out;
    const Json& v = (*all)[index];
    const auto text = [](const Json* j, std::string& to) {
        if (j && j->as_string()) to = *j->as_string();
    };
    const auto number = [](const Json* j, float& to) {
        if (j && j->as_number()) to = static_cast<float>(*j->as_number());
    };
    const auto flag = [](const Json* j, bool& to) {
        if (j && j->as_bool()) to = *j->as_bool();
    };
    text(v.find("clip"), out.clip);
    text(v.find("from"), out.from);
    number(v.find("weight"), out.weight);
    number(v.find("speed"), out.speed);
    flag(v.find("loop"), out.loop);
    number(v.find("time"), out.time);
    number(v.find("blend_in"), out.blend_in);
    number(v.find("blend_out"), out.blend_out);
    number(v.find("restart"), out.restart);
    flag(v.find("additive"), out.additive);
    if (const Json* r = v.find("reference")) {
        text(r->find("clip"), out.reference);
        number(r->find("time"), out.reference_time);
    }
    return out;
}

}  // namespace aether::scene
