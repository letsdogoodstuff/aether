#include <doctest/doctest.h>

#include <atomic>
#include <cmath>
#include <format>
#include <map>
#include <set>

#include "aether/assets/cooked.h"
#include "aether/assets/import.h"
#include "aether/assets/material.h"
#include "aether/assets/mesh.h"
#include "aether/assets/scene.h"
#include "aether/assets/texture.h"
#include "gltf_builder.h"
#include "watch.h"

using namespace aether;
using namespace aether::assets;
using test::Gltf;
using test::json;
using test::ok;

namespace {

Model import_text(const std::string& bytes, const char* name = "m.gltf", const ImportSettings& settings = {},
                  JobSystem* jobs = nullptr) {
    test::TempDir dir;
    dir.write(name, bytes);
    return ok(import_source(ok(read_source(dir.path, name)), settings, {}, jobs));
}

bool has_warning(const Model& m, std::string_view code) {
    return std::ranges::any_of(m.warnings, [&](const Warning& w) { return w.code == code; });
}

}  // namespace

TEST_CASE("a grid gets ordered vertices, LODs with error and tangents") {
    Gltf g;
    test::add_grid(g, test::grid(64));
    const Model m = import_text(g.glb(), "grid.glb");
    REQUIRE(m.meshes.size() == 1);
    const MeshData& mesh = m.meshes[0];
    CHECK(mesh.name == "grid");
    CHECK(mesh.positions.size() == 65 * 65);
    REQUIRE(mesh.submeshes.size() == 1);
    const Submesh& s = mesh.submeshes[0];
    CHECK(mesh.triangles() == 64 * 64 * 2);
    REQUIRE(s.lods.size() >= 3);
    for (std::size_t i = 1; i < s.lods.size(); ++i) {
        CHECK(s.lods[i].index_count < s.lods[i - 1].index_count);
        CHECK(s.lods[i].error >= s.lods[i - 1].error);
    }
    CHECK(s.lods.back().error > 0);
    // U runs along +X and V down, so the tangent is +X and the bitangent w * cross(N, T) is +Y.
    for (const Float4& t : mesh.tangents) {
        CHECK(t[0] > 0.9f);
        CHECK(t[3] == 1.0f);
    }
    CHECK(mesh.bounds.min.x == 0);
    CHECK(mesh.bounds.max.y == 1);
    CHECK(check_model(m).has_value());
}

TEST_CASE("missing normals are flat, duplicate vertices merge, strips and fans become lists") {
    Gltf g;
    // Two triangles of a unit square, unindexed, so two corners repeat.
    const std::vector<float> positions{0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 1, 0, 1, 0, 0, 1, 1, 0};
    Json attributes = Json::make_object();
    attributes.set("POSITION", g.accessor(positions, "VEC3", 3));
    Json primitive = Json::make_object();
    primitive.set("attributes", attributes);
    Json strip_attributes = Json::make_object();
    strip_attributes.set("POSITION", g.accessor(std::vector<float>{0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 1, 0}, "VEC3", 3));
    Json strip = Json::make_object();
    strip.set("attributes", strip_attributes);
    strip.set("mode", 5);
    Json points = strip;
    points.set("mode", 0);
    Json mesh = Json::make_object();
    mesh.set("primitives", Json(Json::Array{primitive, strip, points}));
    g.add("meshes", mesh);
    const Model m = import_text(g.embedded());
    const MeshData& out = m.meshes[0];
    REQUIRE(out.submeshes.size() == 2);
    CHECK(out.positions.size() == 8);
    CHECK(out.triangles() == 4);
    for (const Vec3& n : out.normals) CHECK(n.z == doctest::Approx(1));
    CHECK(has_warning(m, "unsupported_primitive"));
    CHECK(m.meshes[0].name == "mesh0");
}

TEST_CASE("materials, textures and the hit material") {
    Gltf g;
    // 2x2: red and green, one texel transparent.
    const std::string image = test::png(2, 2, {255, 0, 0, 255, 0, 255, 0, 255, 255, 0, 0, 255, 0, 255, 0, 0});
    const std::string mr = test::png(1, 1, {0, 128, 255, 255});
    g.add("images", json(R"({"uri":"data:image/png;base64,)" + test::base64(image) + R"("})"));
    Json view = Json::make_object();
    view.set("bufferView", g.view(mr.data(), mr.size()));
    view.set("mimeType", "image/png");
    g.add("images", view);
    g.add("samplers", json(R"({"wrapS":33071,"wrapT":33648,"magFilter":9728})"));
    g.add("textures", json(R"({"source":0,"sampler":0})"));
    g.add("textures", json(R"({"source":1})"));
    g.add("materials", json(R"({"name":"leaf","alphaMode":"MASK","alphaCutoff":0.25,"doubleSided":true,
      "pbrMetallicRoughness":{"baseColorTexture":{"index":0,"extensions":{"KHR_texture_transform":{"scale":[2,2]}}},
        "metallicFactor":0.5,"metallicRoughnessTexture":{"index":1}},
      "emissiveFactor":[1,0.5,0],"extensions":{"KHR_materials_emissive_strength":{"emissiveStrength":4}}})"));
    g.add("materials", json(R"({"name":"flat","pbrMetallicRoughness":{"baseColorFactor":[0.25,0.5,1,1],
      "roughnessFactor":0.3,"metallicFactor":0},"extensions":{"KHR_materials_sheen":{"sheenRoughnessFactor":1}}})"));
    g.doc.set("extensionsUsed", json(R"(["KHR_texture_transform","KHR_materials_emissive_strength","KHR_materials_sheen"])"));
    test::add_grid(g, test::grid(2), 0);
    const Model m = import_text(g.embedded());

    REQUIRE(m.materials.size() == 2);
    const MaterialData& leaf = m.materials[0];
    CHECK(leaf.alpha_mode == AlphaMode::mask);
    CHECK(leaf.alpha_cutoff == 0.25f);
    CHECK(leaf.double_sided);
    CHECK(leaf.emissive_nits == doctest::Approx(4000));  // peak 1 * strength 4 * 1000 nits
    CHECK(leaf.emissive_color.y == doctest::Approx(0.5));
    CHECK(leaf.base_color_texture.scale.x == 2);
    REQUIRE(m.textures.size() == 2);
    const TextureData& colour = m.textures[static_cast<std::size_t>(leaf.base_color_texture.texture)];
    CHECK(colour.srgb);
    CHECK(colour.wrap_u == Wrap::clamp);
    CHECK(colour.wrap_v == Wrap::mirror);
    CHECK(colour.nearest);
    CHECK(colour.alpha_cutoff == 0.25f);
    CHECK_FALSE(m.textures[static_cast<std::size_t>(leaf.metallic_roughness_texture.texture)].srgb);

    CHECK(leaf.hit.roughness == doctest::Approx(128.0 / 255));
    CHECK(leaf.hit.metallic == doctest::Approx(0.5));
    CHECK(leaf.hit.base_color.x == doctest::Approx(0.5));
    CHECK(leaf.hit.base_color_error == doctest::Approx(std::sqrt((0.25 + 0.25 + 0) / 3.0)));
    CHECK(leaf.hit.opacity == doctest::Approx(0.75));  // fraction of texels that pass the mask

    const HitMaterial& flat = m.materials[1].hit;
    CHECK(flat.base_color == Vec3{0.25f, 0.5f, 1});
    CHECK(flat.roughness == 0.3f);
    CHECK(flat.base_color_error == 0);
    CHECK(flat.opacity == 1);
    CHECK(has_warning(m, "unsupported_extension"));

    // Constant-cost sampling agrees with the source texels: (0.25, 0.25) of a 2x2 texture, scaled by 2.
    const HitSample hit = sample_hit_material(leaf, m.textures, {0.125f, 0.125f}, {});
    CHECK(hit.base_color.x == doctest::Approx(1));
    CHECK(hit.opacity == 1);
    CHECK(hit.metallic == doctest::Approx(0.5));
    const HitSample hole = sample_hit_material(leaf, m.textures, {0.375f, 0.375f}, {});
    CHECK(hole.opacity == 0);
}

TEST_CASE("an unlit material keeps its colour and texture, gives no light and is matt for rays; colours of vertices bring no warning") {
    Gltf g;
    Json image = Json::make_object();
    image.set("uri", "data:image/png;base64," + test::base64(test::png(2, 2, std::vector<std::uint8_t>(16, 128))));
    g.add("images", image);
    g.add("textures", json(R"({"source":0})"));
    g.add("materials", json(R"({"name":"sign","pbrMetallicRoughness":{"baseColorFactor":[0.25,0.5,1,1],"baseColorTexture":{"index":0},"roughnessFactor":0.1},
      "emissiveFactor":[1,1,1],"extensions":{"KHR_materials_unlit":{}}})"));
    g.doc.set("extensionsUsed", json(R"(["KHR_materials_unlit"])"));
    test::add_grid(g, test::grid(2), 0);
    const Model m = import_text(g.embedded());
    REQUIRE(m.materials.size() == 1);
    const MaterialData& sign = m.materials[0];
    CHECK(sign.unlit);
    CHECK(sign.base_color == Vec3{0.25f, 0.5f, 1});
    CHECK(sign.base_color_texture.texture == 0);
    CHECK(sign.emissive_nits == 0);
    CHECK(sign.emissive_texture.texture < 0);
    CHECK(sign.metallic == 0);
    CHECK(sign.roughness == 1);
    CHECK_FALSE(has_warning(m, "not_drawn"));
}

TEST_CASE("material extensions arrive with their textures, each sampled and transformed its own way") {
    Gltf g;
    Json image = Json::make_object();
    image.set("uri", "data:image/png;base64," + test::base64(test::png(2, 2, std::vector<std::uint8_t>(16, 128))));
    g.add("images", image);
    g.add("samplers", json(R"({"wrapS":33071,"wrapT":33071})"));
    g.add("samplers", json(R"({"wrapS":33648,"wrapT":10497,"magFilter":9728})"));
    g.add("textures", json(R"({"source":0})"));
    g.add("textures", json(R"({"source":0,"sampler":0})"));
    g.add("textures", json(R"({"source":0,"sampler":1})"));
    g.add("materials", json(R"({"name":"glass",
      "pbrMetallicRoughness":{"baseColorTexture":{"index":0,"extensions":{"KHR_texture_transform":{"scale":[2,3]}}}},
      "normalTexture":{"index":1,"extensions":{"KHR_texture_transform":{"offset":[0.5,0.25],"rotation":1}}},
      "emissiveFactor":[0,0.5,0],
      "extensions":{
        "KHR_materials_emissive_strength":{"emissiveStrength":8},
        "KHR_materials_ior":{"ior":1.33},
        "KHR_materials_specular":{"specularFactor":0.5,"specularColorFactor":[2,1,0.5],
          "specularTexture":{"index":1},"specularColorTexture":{"index":2}},
        "KHR_materials_clearcoat":{"clearcoatFactor":0.75,"clearcoatRoughnessFactor":0.25,"clearcoatTexture":{"index":1},
          "clearcoatRoughnessTexture":{"index":2,"extensions":{"KHR_texture_transform":{"scale":[4,4]}}},
          "clearcoatNormalTexture":{"index":0,"scale":0.5}},
        "KHR_materials_transmission":{"transmissionFactor":0.9,"transmissionTexture":{"index":2}},
        "KHR_materials_volume":{"thicknessFactor":0.2,"thicknessTexture":{"index":0},"attenuationDistance":3,
          "attenuationColor":[0.5,0.75,1]}}})"));
    g.add("materials", json(R"({"name":"plain"})"));
    g.doc.set("extensionsUsed", json(R"(["KHR_texture_transform","KHR_materials_emissive_strength","KHR_materials_ior",
      "KHR_materials_specular","KHR_materials_clearcoat","KHR_materials_transmission","KHR_materials_volume"])"));
    g.doc.set("extensionsRequired", json(R"(["KHR_materials_transmission","KHR_materials_volume","KHR_materials_ior",
      "KHR_materials_specular","KHR_materials_clearcoat"])"));
    test::add_grid(g, test::grid(2), 0);
    const Model m = import_text(g.embedded());
    CHECK_FALSE(has_warning(m, "unsupported_extension"));
    REQUIRE(m.materials.size() == 2);
    const MaterialData& glass = m.materials[0];
    CHECK(glass.emissive_nits == doctest::Approx(4000));  // 0.5 * 8 * 1000
    CHECK(glass.ior == doctest::Approx(1.33));
    CHECK(glass.specular == 0.5f);
    CHECK(glass.specular_color == Vec3{2, 1, 0.5f});
    CHECK(glass.clearcoat == 0.75f);
    CHECK(glass.clearcoat_roughness == 0.25f);
    CHECK(glass.clearcoat_normal_scale == 0.5f);
    CHECK(glass.transmission == doctest::Approx(0.9));
    CHECK(glass.thickness == doctest::Approx(0.2));
    CHECK(glass.attenuation_distance == 3);
    CHECK(glass.attenuation_color == Vec3{0.5f, 0.75f, 1});
    for (const TextureRef* r : texture_refs(glass)) {
        const bool absent = r == &glass.metallic_roughness_texture || r == &glass.emissive_texture || r == &glass.occlusion_texture;
        CHECK((r->texture >= 0) != absent);
    }
    const auto sampled = [&](const TextureRef& r) -> const TextureData& { return m.textures.at(static_cast<std::size_t>(r.texture)); };
    CHECK(glass.base_color_texture.scale.y == 3);
    CHECK(glass.normal_texture.offset.x == 0.5f);
    CHECK(glass.normal_texture.rotation == 1);
    CHECK(glass.normal_texture.scale.x == 1);
    CHECK(glass.clearcoat_roughness_texture.scale.x == 4);
    CHECK(glass.transmission_texture.scale.x == 1);
    CHECK(sampled(glass.base_color_texture).wrap_u == Wrap::repeat);
    CHECK(sampled(glass.normal_texture).wrap_u == Wrap::clamp);
    CHECK(sampled(glass.transmission_texture).wrap_u == Wrap::mirror);
    CHECK(sampled(glass.transmission_texture).wrap_v == Wrap::repeat);
    CHECK(sampled(glass.transmission_texture).nearest);
    CHECK(sampled(glass.specular_color_texture).srgb);
    CHECK_FALSE(sampled(glass.specular_texture).srgb);
    CHECK(sampled(glass.clearcoat_normal_texture).usage == TextureUsage::normal);

    const MaterialData& plain = m.materials[1];
    CHECK(plain.ior == 1.5f);
    CHECK(plain.specular == 1);
    CHECK(plain.transmission == 0);
    CHECK(plain.clearcoat == 0);
    CHECK(plain.attenuation_distance == 0);

    const auto cooked = write_cooked(m, "k");
    const auto back = read_cooked(cooked);
    REQUIRE(back.has_value());
    CHECK(back->model.materials == m.materials);
}

TEST_CASE("a file that is not glTF is called that") {
    const auto message = [](std::string_view content) {
        const auto made = import_source({.path = "junk.glb", .bytes = platform::LargeString(content)});
        REQUIRE_FALSE(made.has_value());
        return made.error().front().message;
    };
    for (const std::string_view junk : {"hello there", "", "\x89PNG\r\n", "[1,2]"}) CHECK(message(junk) == "not a glTF file");
    CHECK(message(" \r\n{broken") != "not a glTF file");  // damaged JSON says where
}

TEST_CASE("hierarchy, matrix nodes, lights and cameras convert and instantiate") {
    Gltf g;
    g.doc.set("extensionsUsed", json(R"(["KHR_lights_punctual"])"));
    g.doc.set("extensions", json(R"({"KHR_lights_punctual":{"lights":[
      {"type":"directional","intensity":1000,"color":[1,0.5,0.25]},
      {"type":"point","intensity":100},
      {"type":"spot","intensity":10,"range":5,"spot":{"innerConeAngle":0.2,"outerConeAngle":0.4}}]}})"));
    g.add("cameras", json(R"({"type":"perspective","perspective":{"yfov":0.8,"znear":0.2}})"));
    g.add("cameras", json(R"({"type":"orthographic","orthographic":{"xmag":3,"ymag":2,"znear":0.1,"zfar":50}})"));
    test::add_grid(g, test::grid(2));  // node 0
    // Children listed before their parent; the matrix is 90 degrees about +Y, scale 2, at (1,2,3).
    g.add("nodes", json(R"({"name":"lamp","extensions":{"KHR_lights_punctual":{"light":1}}})"));
    g.add("nodes", json(R"({"name":"root","children":[0,1,3,4,5],"matrix":[0,0,-2,0, 0,2,0,0, 2,0,0,0, 1,2,3,1]})"));
    g.add("nodes", json(R"({"name":"lamp","camera":0,"extensions":{"KHR_lights_punctual":{"light":0}}})"));
    g.add("nodes", json(R"({"camera":1})"));
    g.add("nodes", json(R"({"name":"a/b","extensions":{"KHR_lights_punctual":{"light":2}},"translation":[0,1,0]})"));
    ImportSettings settings;
    settings.scale = 2;
    const Model m = import_text(g.embedded(), "s.gltf", settings);

    REQUIRE(m.nodes.size() == 6);
    CHECK(m.nodes[0].name == "root");
    for (std::size_t i = 1; i < 6; ++i) CHECK(m.nodes[i].parent == 0);
    const scene::Transform& t = m.nodes[0].local;
    CHECK(t.position == Vec3{2, 4, 6});
    CHECK(t.scale.x == doctest::Approx(2));
    CHECK(t.rotation.y == doctest::Approx(std::sqrt(0.5)));
    CHECK(t.rotation.w == doctest::Approx(std::sqrt(0.5)));
    // The composed matrix is the source one again.
    const Mat4 composed = compose(t.position, t.rotation, t.scale);
    CHECK(composed.m[2] == doctest::Approx(-2));
    CHECK(composed.m[8] == doctest::Approx(2));

    const auto& sun = std::get<scene::DirectionalLight>(m.lights[0].light);
    CHECK(sun.lux == 1000);
    const auto& point = std::get<scene::PointLight>(m.lights[1].light);
    CHECK(point.lumens == doctest::Approx(400 * 3.14159265));
    CHECK(point.range == doctest::Approx(100));
    const auto& spot = std::get<scene::SpotLight>(m.lights[2].light);
    CHECK(spot.range == 10);
    CHECK(spot.outer_angle == doctest::Approx(0.4));
    CHECK(m.cameras[0].camera.fov_y == doctest::Approx(0.8));
    CHECK(m.cameras[0].camera.near_plane == doctest::Approx(0.4));
    CHECK(m.cameras[1].camera.projection == scene::Projection::orthographic);
    CHECK(m.cameras[1].camera.ortho_height == 8);

    scene::World world;
    const EntityId root = ok(instantiate(world, m, "s.gltf", "room"));
    CHECK(world.size() == 7);
    CHECK(world.find_path("/room/root/lamp").has_value());
    CHECK(world.find_path("/room/root/lamp_2").has_value());
    CHECK(world.find_path("/room/root/a_b").has_value());
    const auto references = asset_references(world.snapshot());
    REQUIRE(references.size() == 1);
    CHECK(references[0] == "s.gltf#mesh/grid");
    // A clash fails as a whole.
    CHECK_FALSE(instantiate(world, m, "s.gltf", "room").has_value());
    CHECK(world.size() == 7);
    CHECK(world.alive(root));
}

TEST_CASE("skins and animations are read but not evaluated") {
    Gltf g;
    g.add("nodes", json(R"({"name":"hip","children":[1]})"));
    g.add("nodes", json(R"({"name":"knee"})"));
    std::vector<float> matrices(32, 0.0f);
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 4; ++i) matrices[static_cast<std::size_t>(j * 16 + i * 5)] = 1;
        matrices[static_cast<std::size_t>(j * 16 + 12)] = 1;
    }
    Json skin = Json::make_object();
    skin.set("joints", json("[1,0]"));
    skin.set("inverseBindMatrices", g.accessor(matrices, "MAT4", 16));
    g.add("skins", skin);
    const auto times = g.accessor(std::vector<float>{0, 1}, "SCALAR", 1);
    const auto moves = g.accessor(std::vector<float>{0, 0, 0, 0, 1, 0}, "VEC3", 3);
    Json animation = json(R"({"name":"walk","channels":[{"sampler":0,"target":{"node":1,"path":"translation"}}]})");
    Json sampler = Json::make_object();
    sampler.set("input", times);
    sampler.set("output", moves);
    animation.set("samplers", Json(Json::Array{sampler}));
    g.add("animations", animation);
    const Model m = import_text(g.embedded());
    REQUIRE(m.skins.size() == 1);
    CHECK(m.skins[0].joints == std::vector<std::uint32_t>{1, 0});
    CHECK(m.skins[0].inverse_bind[1].m[12] == 1);
    REQUIRE(m.animations.size() == 1);
    CHECK(m.animations[0].channels[0].node == 1);
    CHECK(m.animations[0].channels[0].times == LargeVector<float>{0, 1});
    CHECK(m.animations[0].channels[0].values[4] == 1);
}

TEST_CASE("external files, percent escapes, sparse and normalised accessors") {
    test::TempDir dir;
    Gltf g;
    const std::vector<float> positions{0, 0, 0, 1, 0, 0, 0, 1, 0};
    const std::vector<std::uint16_t> uvs{0, 0, 65535, 0, 0, 65535};
    Json attributes = Json::make_object();
    attributes.set("POSITION", g.accessor(positions, "VEC3", 3));
    const auto uv = g.accessor(uvs, "VEC2", 2);
    attributes.set("TEXCOORD_0", uv);
    // Move vertex 2 to (0,3,0) through a sparse override.
    const std::uint16_t at = 2;
    const float moved[3] = {0, 3, 0};
    const auto index_view = g.view(&at, sizeof at);
    const auto value_view = g.view(moved, sizeof moved);
    Json accessors = *g.doc.find("accessors");
    Json::Array list = *accessors.as_array();
    list[uv].set("normalized", true);
    Json sparse = json(R"({"count":1,"indices":{"componentType":5123},"values":{}})");
    Json indices = *sparse.find("indices");
    indices.set("bufferView", index_view);
    Json values = *sparse.find("values");
    values.set("bufferView", value_view);
    sparse.set("indices", indices);
    sparse.set("values", values);
    list[0].set("sparse", sparse);
    g.doc.set("accessors", Json(list));
    Json primitive = Json::make_object();
    primitive.set("attributes", attributes);
    Json mesh = Json::make_object();
    mesh.set("primitives", Json(Json::Array{primitive}));
    g.add("meshes", mesh);
    dir.write("models/a b.bin", g.bin);
    dir.write("models/m.gltf", g.text("a%20b.bin"));
    const SourceBundle bundle = ok(read_source(dir.path, "models/m.gltf"));
    CHECK(bundle.dependencies == std::vector<std::string>{"models/a b.bin"});
    const Model m = ok(import_source(bundle));
    CHECK(m.meshes[0].bounds.max.y == 3);
    bool one = false;
    for (const Vec2& t : m.meshes[0].uv0) one = one || t.y == 1.0f;
    CHECK(one);
}

TEST_CASE("cooking round-trips, and the key follows content and settings") {
    Gltf g;
    g.add("images", json(R"({"uri":"data:image/png;base64,)" + test::base64(test::png(3, 5, std::vector<std::uint8_t>(60, 200))) + R"("})"));
    g.add("textures", json(R"({"source":0})"));
    g.add("materials", json(R"({"normalTexture":{"index":0}})"));
    test::add_grid(g, test::grid(16), 0);
    test::TempDir dir;
    dir.write("m.glb", g.glb());
    const SourceBundle bundle = ok(read_source(dir.path, "m.glb"));
    JobSystem jobs(3);
    const Model serial = ok(import_source(bundle));
    const Model parallel = ok(import_source(bundle, {}, {}, &jobs));
    CHECK(serial == parallel);  // deterministic

    const std::string key = cache_key(bundle, {});
    const auto cooked = write_cooked(serial, key);
    const Cooked back = ok(read_cooked(cooked));
    CHECK(back.key == key);
    CHECK(back.model == serial);
    CHECK(write_cooked(back.model, key) == cooked);

    ImportSettings other;
    other.max_lods = 2;
    CHECK(cache_key(bundle, other) != key);
    SourceBundle changed = bundle;
    changed.bytes.back() ^= 1;
    CHECK(cache_key(changed, {}) != key);
}

TEST_CASE("mips average colour in linear light, renormalise normals and keep alpha coverage") {
    TextureData colour;
    colour.srgb = true;
    colour.mips = {{2, 1, {0, 0, 0, 255, 255, 255, 255, 255}}};
    build_mips(colour, false);
    REQUIRE(colour.mips.size() == 2);
    CHECK(colour.mips[1].bytes[0] == 188);  // 50% linear, not 128

    TextureData data = colour;
    data.srgb = false;
    build_mips(data, false);
    CHECK(data.mips[1].bytes[0] == 128);

    TextureData normal;
    normal.usage = TextureUsage::normal;
    normal.mips = {{2, 1, {255, 128, 128, 255, 128, 255, 128, 255}}};  // +X and +Y
    build_mips(normal, false);
    const auto& n = normal.mips[1].bytes;
    const float x = n[0] / 127.5f - 1, y = n[1] / 127.5f - 1, z = n[2] / 127.5f - 1;
    CHECK(std::sqrt(x * x + y * y + z * z) == doctest::Approx(1).epsilon(0.01));
    CHECK(x == doctest::Approx(y).epsilon(0.02));

    // A transparent texel's colour does not bleed into its neighbours.
    TextureData cutout;
    cutout.mips = {{2, 1, {200, 0, 0, 255, 0, 200, 0, 0}}};
    build_mips(cutout, true);
    CHECK(cutout.mips[1].bytes[0] == 200);
    CHECK(cutout.mips[1].bytes[1] == 0);

    // Noise with 30% of texels above the cutoff: plain averaging would lose nearly all of it.
    TextureData leaves;
    LargeVector<std::uint8_t> texels(128 * 128 * 4, 255);
    std::uint32_t seed = 1;
    for (std::size_t i = 3; i < texels.size(); i += 4) {
        seed = seed * 1664525 + 1013904223;
        const std::uint32_t r = seed >> 16;
        texels[i] = static_cast<std::uint8_t>(r % 10 < 3 ? 200 + r % 50 : r % 60);
    }
    leaves.alpha_cutoff = 0.5f;
    leaves.mips = {{128, 128, texels}};
    TextureData plain = leaves;
    plain.alpha_cutoff = -1;
    build_mips(leaves, true);
    build_mips(plain, true);
    const float wanted = alpha_coverage(leaves.mips[0], 0.5f);
    for (std::size_t level = 1; level <= 3; ++level) {
        CHECK(alpha_coverage(leaves.mips[level], 0.5f) == doctest::Approx(wanted).epsilon(0.15));
    }
    CHECK(alpha_coverage(plain.mips[3], 0.5f) < wanted / 3);

    TextureData odd;
    odd.mips = {{5, 3, LargeVector<std::uint8_t>(60, 77)}};
    build_mips(odd, false, 2);
    CHECK(odd.mips.front().width == 2);
    CHECK(odd.mips.back().width == 1);
    CHECK(odd.mips.back().bytes[0] == 77);
}

TEST_CASE("a spot light keeps its peak candela through the engine's lumen definition") {
    struct Cone {
        double inner, outer, candela;
    };
    const Cone cones[] = {{0, 0.02, 1000}, {0.019, 0.02, 50}, {0.1, 0.12, 683}, {0, 0.7853981, 10},
                          {0.5, 0.5, 200}, {0.2, 1.5, 5000}, {1.5, 1.55, 3}};
    Gltf g;
    g.doc.set("extensionsUsed", json(R"(["KHR_lights_punctual"])"));
    Json lights = Json::make_array();
    for (const Cone& c : cones) {
        lights.push(json(std::format(R"({{"type":"spot","intensity":{},"spot":{{"innerConeAngle":{},"outerConeAngle":{}}}}})",
                                     c.candela, c.inner, c.outer)));
    }
    lights.push(json(R"({"type":"spot","intensity":7,"spot":{"outerConeAngle":0.001}})"));
    Json extension = Json::make_object();
    extension.set("lights", std::move(lights));
    Json extensions = Json::make_object();
    extensions.set("KHR_lights_punctual", std::move(extension));
    g.doc.set("extensions", std::move(extensions));
    const Model m = import_text(g.embedded());
    REQUIRE(m.lights.size() == std::size(cones) + 1);

    // The renderer's definition (engine/render/src/render_scene.cpp).
    const auto peak = [](const scene::SpotLight& s) {
        const float cos_outer = std::cos(s.outer_angle);
        const float cos_inner = std::max(std::cos(s.inner_angle), cos_outer + 1e-4f);
        return s.lumens / (2 * 3.14159265358979f * ((1 - cos_inner) + (cos_inner - cos_outer) / 2));
    };
    for (std::size_t i = 0; i < std::size(cones); ++i) {
        CAPTURE(i);
        const auto& spot = std::get<scene::SpotLight>(m.lights[i].light);
        CHECK(spot.outer_angle == doctest::Approx(cones[i].outer));
        CHECK(peak(spot) == doctest::Approx(cones[i].candela).epsilon(1e-5));
    }
    const auto& needle = std::get<scene::SpotLight>(m.lights.back().light);
    CHECK(needle.outer_angle == doctest::Approx(0.02));
    CHECK(peak(needle) == doctest::Approx(7).epsilon(1e-5));
    CHECK(has_warning(m, "narrow_spot"));
}

TEST_CASE("the cook step compresses to bc7 and bc5, keeping identity and hit values") {
    Model model;
    LargeVector<std::uint8_t> gradient, normals;
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            gradient.insert(gradient.end(), {static_cast<std::uint8_t>(x * 16), static_cast<std::uint8_t>(y * 4), 64,
                                             static_cast<std::uint8_t>(255 - x * 8)});
            normals.insert(normals.end(), {static_cast<std::uint8_t>(108 + x * 2), static_cast<std::uint8_t>(148 - y * 2), 250, 255});
        }
    }
    model.textures.resize(3);
    model.textures[0].srgb = true;
    model.textures[0].mips = {{16, 16, gradient}};
    model.textures[1].usage = TextureUsage::normal;
    model.textures[1].mips = {{16, 16, normals}};
    model.textures[2].usage = TextureUsage::data;
    model.textures[2].mips = {{6, 6, LargeVector<std::uint8_t>(144, 9)}};
    for (TextureData& t : model.textures) build_mips(t, false);
    MaterialData material;
    material.base_color_texture.texture = 0;
    model.materials = {material};
    const Model source = model;

    JobSystem jobs(4);
    ok(compress_textures(model, TextureCompression::fast, &jobs, 2));
    CHECK(model.textures[0].format == TextureFormat::bc7);
    CHECK(model.textures[1].format == TextureFormat::bc5);
    CHECK(model.textures[2].format == TextureFormat::rgba8);  // 6 is not a multiple of 4
    CHECK(has_warning(model, "uncompressed_texture"));
    CHECK(model.textures[0].content_hash == source.textures[0].content_hash);
    REQUIRE(model.textures[0].mips.size() == 5);
    CHECK(model.textures[0].mips[0].bytes.size() == 16 * 16);
    CHECK(model.textures[0].mips[4].bytes.size() == 16);  // 1x1 is still one block
    for (const std::size_t t : {std::size_t{0}, std::size_t{1}}) {
        const int channels = t == 0 ? 4 : 2;
        for (std::size_t level = 0; level < 5; ++level) {
            const Mip& mip = source.textures[t].mips[level];
            for (std::uint32_t y = 0; y < mip.height; ++y) {
                for (std::uint32_t x = 0; x < mip.width; ++x) {
                    const auto got = read_texel(model.textures[t], level, x, y);
                    for (int c = 0; c < channels; ++c) {
                        const auto k = static_cast<std::size_t>(c);
                        CHECK(std::abs(got[k] - mip.bytes[(y * mip.width + x) * 4 + k]) <= (level == 0 ? 8 : 40));
                    }
                }
            }
        }
    }
    CHECK(read_texel(model.textures[1], 0, 8, 8)[2] > 245);  // rebuilt Z
    const HitSample before = sample_hit_material(material, source.textures, {0.3f, 0.6f}, {});
    const HitSample after = sample_hit_material(material, model.textures, {0.3f, 0.6f}, {});
    CHECK(after.base_color.x == doctest::Approx(before.base_color.x).epsilon(0.05));

    CHECK(check_model(model).has_value());
    CHECK(ok(read_cooked(write_cooked(model, "k"))).model == model);
    Model damaged = model;
    damaged.textures[0].mips[0].bytes.pop_back();
    CHECK_FALSE(check_model(damaged).has_value());

    // Deterministic, and serial equals parallel.
    Model serial = source;
    ok(compress_textures(serial, TextureCompression::fast));
    CHECK(serial == model);

    Model stopped = source;
    const std::atomic<bool> stop{true};
    CHECK_FALSE(compress_textures(stopped, TextureCompression::slow, &jobs, 0, &stop).has_value());
    CHECK(stopped == source);
}

TEST_CASE("a mesh without UVs has no tangents") {
    std::vector<PrimitiveInput> one(1);
    one[0].positions = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
    one[0].indices = {0, 1, 2};
    std::vector<Warning> warnings;
    const MeshData mesh = ok(build_mesh("bare", one, {}, warnings));
    CHECK(mesh.tangents.empty());
    CHECK(mesh.normals.size() == mesh.positions.size());
}

TEST_CASE("an import ends when its pictures unpack to too much, when it takes too long and when it is cancelled") {
    Gltf g;
    const std::string picture = test::png(512, 512, std::vector<std::uint8_t>(512 * 512 * 4, 130));
    for (int i = 0; i < 4; ++i) {
        const std::string own = picture + std::string(static_cast<std::size_t>(i), '\0');  // four pictures, not one
        Json image = json(R"({"mimeType":"image/png"})");
        image.set("bufferView", g.view(own.data(), own.size()));
        g.add("images", std::move(image));
        Json texture = json("{}");
        texture.set("source", i);
        g.add("textures", std::move(texture));
        Json material = json(R"({"pbrMetallicRoughness":{"baseColorTexture":{}}})");
        Json base = json("{}");
        base.set("index", i);
        material.set("pbrMetallicRoughness", Json(Json::Object{{"baseColorTexture", base}}));
        g.add("materials", std::move(material));
    }
    test::add_grid(g, test::grid(4), 0);
    test::TempDir dir;
    dir.write("four.glb", g.glb());
    const SourceBundle bundle = ok(read_source(dir.path, "four.glb"));
    CHECK(import_source(bundle).has_value());
    const auto why = [&](const ImportLimits& limits) {
        const auto model = import_source(bundle, {}, limits);
        return model ? std::string("imported") : model.error().front().message;
    };
    CHECK(why({.max_unpacked_bytes = 3 << 20}).find("unpack") != std::string::npos);  // one takes 1 MiB and more
    CHECK(why({.max_processor_seconds = 1e-7}).find("processor time") != std::string::npos);
    const std::atomic<bool> stop{true};
    CHECK(why({.cancel = &stop}).find("cancelled") != std::string::npos);
}

TEST_CASE("a cooked file is held to what the importer would have made") {
    Model model;
    model.nodes.push_back({});
    AnimationData clip;
    AnimationChannel channel;
    channel.node = 0;
    channel.path = ChannelPath::translation;
    channel.times = {0, 1};
    channel.values = {0, 0, 0};  // one key's worth for two keys
    clip.channels.push_back(channel);
    model.animations.push_back(clip);
    const auto written = write_cooked(model, "k");
    CHECK_FALSE(read_cooked(written).has_value());
    model.animations.clear();
    CHECK(read_cooked(write_cooked(model, "k")).has_value());
    model.textures.push_back({});
    model.textures[0].key = "../../x";
    CHECK_FALSE(read_cooked(write_cooked(model, "k")).has_value());
}

TEST_CASE("levels of detail open no cracks: every border edge of a level is one of the full mesh") {
    // A closed ring of 96 by 48 quads whose two seams are written twice, as exporters do: the second copy a rounding
    // step off the first, with a normal and a colour of its own. Half way round, one line of corners is split by colour only.
    constexpr std::uint32_t around = 96, across = 48;
    PrimitiveInput p;
    for (std::uint32_t i = 0; i <= around; ++i)
        for (std::uint32_t j = 0; j <= across; ++j) {
            const float u = static_cast<float>(i % around) * 6.2831853f / around, v = static_cast<float>(j % across) * 6.2831853f / across;
            const float bumps = 1 + 0.15f * std::sin(7 * u) * std::sin(5 * v), r = 0.3f * bumps;
            const float off = (i == around || j == across) ? 3e-7f : 0.0f;
            p.positions.push_back({(1 + r * std::cos(v)) * std::cos(u) + off, r * std::sin(v) + off, (1 + r * std::cos(v)) * std::sin(u)});
            p.normals.push_back({std::cos(v) * std::cos(u), std::sin(v), std::cos(v) * std::sin(u)});
            p.colors.push_back({1, i == around || j == across ? 0.5f : 1.0f, 1, 1});
        }
    for (std::uint32_t i = 0; i < around; ++i)
        for (std::uint32_t j = 0; j < across; ++j) {
            const std::uint32_t a = i * (across + 1) + j, b = a + across + 1;
            p.indices.insert(p.indices.end(), {a, a + 1, b, b, a + 1, b + 1});
        }
    std::vector<PrimitiveInput> parts{std::move(p)};
    std::vector<Warning> warnings;
    const MeshData mesh = ok(build_mesh("ring", parts, ImportSettings{}, warnings));
    REQUIRE(mesh.submeshes.size() == 1);
    const Submesh& s = mesh.submeshes[0];
    REQUIRE(s.lods.size() > 2);

    // Edges used by one triangle only, between positions rather than vertices.
    std::map<std::array<float, 3>, std::uint32_t> places;
    std::vector<std::uint32_t> place;
    for (const Vec3& v : mesh.positions) place.push_back(places.try_emplace({v.x, v.y, v.z}, static_cast<std::uint32_t>(places.size())).first->second);
    const auto borders = [&](const Lod& lod) {
        std::map<std::pair<std::uint32_t, std::uint32_t>, int> uses;
        for (std::uint32_t t = 0; t < lod.index_count; t += 3)
            for (std::uint32_t k = 0; k < 3; ++k) {
                const std::uint32_t a = place[mesh.indices[lod.index_offset + t + k]], b = place[mesh.indices[lod.index_offset + t + (k + 1) % 3]];
                if (a != b) ++uses[{std::min(a, b), std::max(a, b)}];
            }
        std::set<std::pair<std::uint32_t, std::uint32_t>> out;
        for (const auto& [edge, n] : uses)
            if (n == 1) out.insert(edge);
        return out;
    };
    const auto full = borders(s.lods.front());
    CHECK(full.empty());  // the two copies of a seam are one place
    std::vector<const Lod*> levels;
    for (const Lod& lod : s.lods) levels.push_back(&lod);
    for (std::size_t n = 0; n < levels.size(); ++n) {
        std::size_t open = 0;
        for (const auto& edge : borders(*levels[n])) open += !full.contains(edge);
        CHECK_MESSAGE(open == 0, "level ", n, " of ", levels.size(), ", ", levels[n]->index_count / 3, " triangles: ", open, " open edges");
    }
}

TEST_CASE("levels of detail open no slit between the parts of a mesh") {
    // The same closed ring in two materials, cut along a wavy line. Each part is simplified by itself.
    constexpr std::uint32_t around = 96, across = 48;
    std::vector<PrimitiveInput> parts(2);
    std::array<std::map<std::uint32_t, std::uint32_t>, 2> used;
    const auto corner = [&](std::size_t part, std::uint32_t i, std::uint32_t j) {
        i %= around, j %= across;
        const auto [at, added] = used[part].try_emplace(i * across + j, static_cast<std::uint32_t>(parts[part].positions.size()));
        if (added) {
            const float u = static_cast<float>(i) * 6.2831853f / around, v = static_cast<float>(j) * 6.2831853f / across;
            const float r = 0.3f * (1 + 0.15f * std::sin(7 * u) * std::sin(5 * v));
            parts[part].positions.push_back({(1 + r * std::cos(v)) * std::cos(u), r * std::sin(v), (1 + r * std::cos(v)) * std::sin(u)});
            parts[part].normals.push_back({std::cos(v) * std::cos(u), std::sin(v), std::cos(v) * std::sin(u)});
        }
        return at->second;
    };
    for (std::uint32_t i = 0; i < around; ++i)
        for (std::uint32_t j = 0; j < across; ++j) {
            const std::size_t part = static_cast<float>(j) < 20 + 9 * std::sin(static_cast<float>(i) * 6.2831853f * 3 / around) ? 0 : 1;
            const std::uint32_t a = corner(part, i, j), b = corner(part, i + 1, j), c = corner(part, i, j + 1), d = corner(part, i + 1, j + 1);
            parts[part].indices.insert(parts[part].indices.end(), {a, c, b, b, c, d});
        }
    parts[0].material = 0;
    parts[1].material = 1;
    std::vector<Warning> warnings;
    const MeshData mesh = ok(build_mesh("ring", parts, ImportSettings{}, warnings));
    REQUIRE(mesh.submeshes.size() == 2);

    std::map<std::array<float, 3>, std::uint32_t> places;
    std::vector<std::uint32_t> place;
    for (const Vec3& v : mesh.positions) place.push_back(places.try_emplace({v.x, v.y, v.z}, static_cast<std::uint32_t>(places.size())).first->second);
    const std::size_t levels = std::max(mesh.submeshes[0].lods.size(), mesh.submeshes[1].lods.size());
    REQUIRE(levels > 2);
    // Level k of the mesh is level k of every part, or its coarsest one.
    for (std::size_t k = 0; k < levels; ++k) {
        std::map<std::pair<std::uint32_t, std::uint32_t>, int> uses;
        for (const Submesh& s : mesh.submeshes) {
            const Lod& lod = s.lods[std::min(k, s.lods.size() - 1)];
            for (std::uint32_t t = 0; t < lod.index_count; t += 3)
                for (std::uint32_t e = 0; e < 3; ++e) {
                    const std::uint32_t a = place[mesh.indices[lod.index_offset + t + e]], b = place[mesh.indices[lod.index_offset + t + (e + 1) % 3]];
                    ++uses[{std::min(a, b), std::max(a, b)}];
                }
        }
        const auto open = std::ranges::count_if(uses, [](const auto& u) { return u.second == 1; });
        CHECK_MESSAGE(open == 0, "level ", k, " of ", levels, ": ", open, " open edges");
    }
}

TEST_CASE("levels made side by side are the same bytes as made one after another") {
    Gltf g;
    test::add_grid(g, test::grid(128), -1, "first");
    test::add_grid(g, test::grid(160), -1, "second");
    const std::string bytes = g.glb();
    const auto alone = write_cooked(import_text(bytes), "k");
    for (const unsigned workers : {1u, 2u, 3u, 7u}) {
        JobSystem jobs(workers);
        for (int again = 0; again < 3; ++again) {
            const Model m = import_text(bytes, "m.gltf", {}, &jobs);
            REQUIRE(m.meshes.size() == 2);
            REQUIRE(m.meshes[0].submeshes[0].lods.size() > 2);
            CHECK(write_cooked(m, "k") == alone);
        }
    }
}

TEST_CASE("while a game is playing one level is made at a time, otherwise two, and the bytes are the same") {
    Gltf g;
    test::add_grid(g, test::grid(160));
    test::TempDir dir;
    dir.write("m.gltf", g.glb());
    const SourceBundle source = ok(read_source(dir.path, "m.gltf"));
    JobSystem jobs(3);
    std::atomic<bool> playing{false};
    ImportLimits limits;
    limits.one_level_at_a_time = &playing;
    const auto cooked = [&] { return write_cooked(ok(import_source(source, {}, limits, &jobs)), "k"); };
    const auto stopped = cooked();
    playing = true;
    CHECK(cooked() == stopped);

    // How many levels were being made at once, at the most. Counted, not timed.
    const auto at_once = [&] {
        const test::Grid grid = test::grid(160);
        PrimitiveInput p;
        for (std::size_t i = 0; i + 2 < grid.positions.size(); i += 3) p.positions.push_back({grid.positions[i], grid.positions[i + 1], grid.positions[i + 2]});
        p.indices.assign(grid.indices.begin(), grid.indices.end());
        std::vector<Warning> warnings;
        Watch watch(limits);
        const Watched watched(&watch);
        ok(build_mesh("grid", {&p, 1}, {}, warnings, &jobs));
        return watch.levels_at_once.load();
    };
    for (int again = 0; again < 5; ++again) CHECK(at_once() == 1);
    playing = false;
    int most = 0;  // the helper may wake late on a loaded machine, so a few goes
    for (int again = 0; again < 20 && most < 2; ++again) most = std::max(most, at_once());
    CHECK(most == 2);
}
