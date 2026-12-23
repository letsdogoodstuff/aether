#include <cmath>
#include <limits>

#include "aether/core/json.h"
#include "aether/scene/schema.h"
#include "support.h"

using namespace aether;
using namespace aether::scene;
using test::errors;
using test::has_path;
using test::ok;

namespace {
Result<ComponentValue> from(std::string_view component, std::string_view json, std::string_view path = "c") {
    const ComponentSchema* schema = find_component(component);
    REQUIRE(schema != nullptr);
    return component_from_json(default_component(schema->type), ok(parse_json(json)), path);
}
}  // namespace

TEST_CASE("every component round trips its default and is described") {
    CHECK(component_schemas().size() == kComponentTypeCount);
    for (const ComponentSchema& schema : component_schemas()) {
        CAPTURE(schema.name);
        ComponentValue value = default_component(schema.type);
        CHECK(type_of(value) == schema.type);
        for (const FieldSchema& f : schema.fields) CHECK(f.get(value) == f.default_value);
        if (auto* name = std::get_if<Name>(&value)) name->value = "n";
        Errors bad;
        validate_component(value, "c", bad);
        CHECK(bad.empty());
        const ComponentValue back =
            ok(component_from_json(default_component(schema.type), component_to_json(value), "c"));
        CHECK(back == value);
        CHECK(describe_component(schema.type).find("fields")->as_array()->size() == schema.fields.size());
    }
    CHECK(describe_components().as_array()->size() == kComponentTypeCount);
    CHECK(find_component("material") == nullptr);
}

TEST_CASE("invalid values give the exact path and every error") {
    const auto all = errors(from("Material", R"({"roughness":1.7,"metallic":"yes","shine":1,"base_color":[1,2,3]})",
                                 "ops[3].set.Material"));
    CHECK(all.size() == 4);
    CHECK(has_path(all, "ops[3].set.Material.roughness"));
    CHECK(has_path(all, "ops[3].set.Material.metallic"));
    CHECK(has_path(all, "ops[3].set.Material.shine"));
    CHECK(has_path(all, "ops[3].set.Material.base_color"));
    CHECK(all.front().code == ErrorCode::invalid_value);
    CHECK(all.front().got == Json(1.7f));

    CHECK(has_path(errors(from("PointLight", R"({"lumens":-1})")), "c.lumens"));
    CHECK(has_path(errors(from("PointLight", R"({"lumens":1e300})")), "c.lumens"));
    CHECK(has_path(errors(from("Camera", R"({"projection":"fisheye"})")), "c.projection"));
    CHECK(has_path(errors(from("Camera", R"({"near_plane":10,"far_plane":1})")), "c.far_plane"));
    CHECK(has_path(errors(from("SpotLight", R"({"inner_angle":1.0,"outer_angle":0.5})")), "c.inner_angle"));
    CHECK(has_path(errors(from("Transform", R"({"rotation":[0,0,0,0]})")), "c.rotation"));
    CHECK(has_path(errors(from("Transform", R"({"position":[1,2]})")), "c.position"));
    CHECK(has_path(errors(from("Transform", R"({"position":[1,2,"3"]})")), "c.position"));
    CHECK(has_path(errors(from("Transform", R"([])", "c")), "c"));
    for (const char* name : {R"("")", R"("a/b")", R"(".")", R"("..")", R"("a\nb")", R"("a\u0000b")", "5"}) {
        CAPTURE(name);
        CHECK(has_path(errors(from("Name", std::string(R"({"value":)") + name + "}")), "c.value"));
    }
    const std::string huge(100'000, 'x');
    const auto long_error = errors(from("MeshRenderer", "{\"mesh\":\"" + huge + "\",\"" + huge + "\":1}"));
    for (const Error& e : long_error) CHECK(write_json(to_json(e)).size() < 1000);
}

TEST_CASE("typed values are validated too") {
    Errors out;
    Material m;
    m.roughness = std::numeric_limits<float>::quiet_NaN();
    m.base_color_texture = "\xff";
    validate_component(m, "Material", out);
    CHECK(has_path(out, "Material.roughness"));
    CHECK(has_path(out, "Material.base_color_texture"));
    out.clear();
    Camera camera;
    camera.projection = static_cast<Projection>(9);
    validate_component(camera, "Camera", out);
    CHECK(has_path(out, "Camera.projection"));
}

TEST_CASE("accepted input forms") {
    const auto light = std::get<PointLight>(ok(from("PointLight", R"({"color":{"srgb":"#ffb070"}})")));
    CHECK(light.color.x == doctest::Approx(1.0));
    CHECK(light.color.y == doctest::Approx(0.4342).epsilon(0.001));
    CHECK_FALSE(from("PointLight", R"({"color":{"srgb":"#ffb07"}})"));

    CHECK(std::get<Camera>(ok(from("Camera", R"({"fov_y":{"deg":90}})"))).fov_y == doctest::Approx(1.5707963));
    CHECK_FALSE(from("Camera", R"({"fov_y":{"deg":90,"rad":1}})"));
    CHECK_FALSE(from("Camera", R"({"ortho_height":{"deg":90}})"));  // not an angle

    const auto turned = std::get<Transform>(ok(from("Transform", R"({"rotation":{"deg":[0,90,0]}})")));
    CHECK(turned.rotation.y == doctest::Approx(0.7071068));
    CHECK(turned.rotation.w == doctest::Approx(0.7071068));
    const auto scaled = std::get<Transform>(ok(from("Transform", R"({"rotation":[0,0,0,2]})")));
    CHECK(scaled.rotation.w == 1.0f);

    // A partial patch keeps the rest.
    Material base;
    base.metallic = 1.0f;
    const auto patched = component_from_json(base, ok(parse_json(R"({"roughness":0.2})")), "m");
    CHECK(std::get<Material>(ok(patched)).metallic == 1.0f);
}

TEST_CASE("range bounds are inclusive and survive a round trip") {
    for (const ComponentSchema& schema : component_schemas()) {
        for (const FieldSchema& f : schema.fields) {
            if (f.type != FieldType::number) continue;
            for (const auto bound : {f.min, f.max}) {
                if (!bound) continue;
                ComponentValue value = default_component(schema.type);
                f.set(value, *bound);
                const Json written = ok(parse_json(write_json(component_to_json(value))));
                CHECK(written.find(f.name)->as_number().has_value());
                const auto back = component_from_json(value, written, "c");
                if (back) CHECK(f.get(*back) == FieldValue(*bound));
                else if (!schema.check) CHECK_FALSE(has_path(back.error(), "c." + std::string(f.name)));
            }
        }
    }
}

TEST_CASE("material alpha, emissive texture and sidedness") {
    const auto made = ok(from("Material", R"({"emissive_texture":"a.glb#texture/glow","alpha_mode":"mask",
        "alpha_cutoff":0.25,"double_sided":true})"));
    const auto& m = std::get<Material>(made);
    CHECK(m.emissive_texture == "a.glb#texture/glow");
    CHECK(m.alpha_mode == AlphaMode::mask);
    CHECK(m.alpha_cutoff == 0.25f);
    CHECK(m.double_sided);
    CHECK(ok(component_from_json(default_component(ComponentType::material), component_to_json(made), "c")) == made);
    CHECK(std::get<Material>(ok(from("Material", R"({"alpha_mode":"blend"})"))).alpha_mode == AlphaMode::blend);
    const Material defaults;
    CHECK(defaults.alpha_mode == AlphaMode::opaque);
    CHECK_FALSE(defaults.double_sided);

    CHECK(has_path(errors(from("Material", R"({"alpha_mode":"cutout"})")), "c.alpha_mode"));
    CHECK(has_path(errors(from("Material", R"({"alpha_mode":1})")), "c.alpha_mode"));
    CHECK(has_path(errors(from("Material", R"({"alpha_cutoff":-0.1})")), "c.alpha_cutoff"));
    CHECK(has_path(errors(from("Material", R"({"double_sided":"yes"})")), "c.double_sided"));
    Material bad;
    bad.alpha_mode = static_cast<AlphaMode>(7);
    Errors out;
    validate_component(bad, "Material", out);
    CHECK(has_path(out, "Material.alpha_mode"));
}
