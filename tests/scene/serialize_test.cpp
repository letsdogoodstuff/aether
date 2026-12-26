#include <cmath>
#include <cmath>
#include <filesystem>

#include "aether/platform/files.h"
#include "aether/scene/cloud_cover.h"
#include "aether/scene/diff.h"
#include "aether/scene/schema.h"
#include "aether/scene/serialize.h"
#include "support.h"
#include "system.h"

using namespace aether;
using namespace aether::scene;
using test::errors;
using test::has_path;
using test::ok;

namespace {
std::string text_of(const World& world) { return ok(save_scene(world)); }
std::string scene_text(const std::string& entities, const std::string& next = "e_0000000000000064") {
    return R"({"format":"aether.scene","version":1,"next_id":")" + next + R"(","entities":[)" + entities + "]}";
}
const std::string kA = R"("id":"e_0000000000000001")";
const std::string kB = R"("id":"e_0000000000000002")";
}  // namespace

TEST_CASE("every component survives save and load, byte for byte") {
    World world;
    const EntityId root = ok(world.create({Name{"root \"quoted\" é"}}));
    for (const ComponentSchema& schema : component_schemas()) {
        ComponentValue value = default_component(schema.type);
        if (auto* name = std::get_if<Name>(&value)) name->value = "named";
        ok(world.create({value}, root));
    }
    ok(world.create({Transform{.position = {0.1f, -1e-7f, 123456.78f}, .rotation = quat_from_euler(0.3f, 1.1f, -2)},
                     Camera{.projection = Projection::orthographic}, MeshRenderer{.mesh = "asset:pine"}},
                    root));
    const EntityId late = ok(world.create());
    const EntityId early = ok(world.create());
    ok(world.set_parent(late, early));  // child listed before its parent
    ok(world.destroy(ok(world.create())));  // next_id is ahead of the largest ID

    const std::string text = text_of(world);
    const World loaded = ok(load_scene(text));
    CHECK(text_of(loaded) == text);
    CHECK(loaded.next_id() == world.next_id());
    CHECK(diff(world.snapshot(), loaded.snapshot()).empty());
    CHECK(loaded.parent(late) == early);
    CHECK(loaded.revision() == 1);
    CHECK(text_of(ok(load_scene(text_of(World{})))) == text_of(World{}));
}

TEST_CASE("save to disk and load back") {
    World world;
    ok(world.create({Name{"a"}}));
    const test::TempDir dir;
    const auto file = dir.path / "scene";
    ok(platform::write_file_atomic(file, text_of(world)));
    CHECK(ok(load_scene(ok(platform::read_file(file)))).find_path("/a"));
}

TEST_CASE("absent fields take defaults") {
    const World world = ok(load_scene(scene_text("{" + kA + R"(,"components":{"PointLight":{"lumens":5}}})")));
    CHECK(world.get<PointLight>(EntityId{1})->range == PointLight{}.range);
}

namespace {
// Another value of the same form: one that the schema allows, unless a rule between fields forbids it.
FieldValue another(const FieldSchema& f) {
    switch (f.type) {
        case FieldType::boolean: return !std::get<bool>(f.default_value);
        case FieldType::number: {
            const float v = std::get<float>(f.default_value), more = v + 0.125f;
            return !f.max || more <= *f.max ? more : v - 0.125f;
        }
        case FieldType::string:
        case FieldType::asset: return std::string("other");
        case FieldType::enumeration: return std::string(f.enum_values.back());
        case FieldType::vec3:
        case FieldType::color: return Vec3{0.25f, 0.5f, 0.75f};
        case FieldType::rotation: return Quat{0, 1, 0, 0};
        case FieldType::json: return Json(Json::Object{{"a", 1}});
        case FieldType::list: return Json(Json::Array{Json(Json::Object{{"clip", "a"}, {"time", 1}, {"name", "b"}})});
    }
    return false;
}
}  // namespace

TEST_CASE("a scene holds only the fields that differ from the default, and comes back the same") {
    std::size_t fields = 0, loaded = 0;
    for (const ComponentSchema& schema : component_schemas()) {
        CAPTURE(schema.name);
        const ComponentValue standard = default_component(schema.type);
        CHECK(component_to_json(standard, Fields::not_default) == Json::make_object());
        for (const FieldSchema& f : schema.fields) {
            CAPTURE(f.name);
            ComponentValue value = standard;
            f.set(value, f.name == "layers" ? FieldValue(Json(Json::Array{Json(Json::Object{{"clip", "a"}})})) : another(f));  // a slot of the Animator
            REQUIRE(value != standard);
            const Json written = component_to_json(value, Fields::not_default), whole = component_to_json(value);
            REQUIRE(written.as_object()->size() == 1);
            REQUIRE(written.find(f.name));
            CHECK(*written.find(f.name) == *whole.find(f.name));
            CHECK(whole.as_object()->size() == schema.fields.size());
            ++fields;
            if (const auto back = component_from_json(standard, written, "c")) {
                ++loaded;
                CHECK(*back == value);
            }
        }
    }
    CHECK(fields > 100);
    CHECK(loaded > fields - 5);  // a rule between fields forbids the others: a light's inner angle above the outer one

    World world;
    ok(world.create({Name{"a"}, PointLight{}, Material{.roughness = 0.25f}}));
    CHECK(text_of(world) == R"({"format":"aether.scene","version":4,"next_id":"e_0000000000000002","entities":[
{"id":"e_0000000000000001","components":{"Name":{"value":"a"},"Material":{"roughness":0.25},"PointLight":{}}}
]}
)");
}

TEST_CASE("a value a bit beside the default, or -0 for 0, is written and stays") {
    Transform t;
    t.position = {-0.0f, 0, 0};
    t.scale = {1, std::nextafter(1.0f, 2.0f), 1};
    World world;
    const EntityId id = ok(world.create({t, SkyLight{.yaw = -0.0f}, Material{.metallic = -0.0f}}));
    const World back = ok(load_scene(text_of(world)));
    CHECK(std::signbit(back.get<Transform>(id)->position.x));
    CHECK(back.get<Transform>(id)->scale.y > 1.0f);
    CHECK(std::signbit(back.get<SkyLight>(id)->yaw));
    CHECK(std::signbit(back.get<Material>(id)->metallic));
    CHECK(text_of(back) == text_of(world));
}

TEST_CASE("a file with every field, as they were, is read as the short one") {
    World world;
    for (const ComponentSchema& schema : component_schemas()) {
        ComponentValue value = default_component(schema.type);
        if (auto* name = std::get_if<Name>(&value)) name->value = "named";
        if (auto* sky = std::get_if<SkyLight>(&value)) sky->cloud_cover = 0.5f;
        ok(world.create({value}));
    }
    const std::string whole = ok(save_scene(world, kSceneLimits, Fields::all)), brief = text_of(world);
    CHECK(whole.contains(R"("lumens":800.0)"));
    CHECK_FALSE(brief.contains("lumens"));
    CHECK(brief.contains(R"("SkyLight":{"cloud_cover":0.5})"));
    CHECK(brief.size() < whole.size() / 2);
    const World from_whole = ok(load_scene(whole)), from_brief = ok(load_scene(brief));
    CHECK(diff(from_whole.snapshot(), from_brief.snapshot()).empty());
    CHECK(text_of(from_whole) == brief);
    CHECK(ok(save_scene(from_brief, kSceneLimits, Fields::all)) == whole);
}

TEST_CASE("scenes of version 1 look as they did") {
    const auto load = [](const std::string& sun, const std::string& sky) {
        const World w = ok(load_scene(R"({"format":"aether.scene","version":1,"next_id":"e_0000000000000009","entities":[)" + sun +
                                      R"({"id":"e_0000000000000002","components":{"SkyLight":)" + sky + "}}]}"));
        return *w.get<SkyLight>(EntityId{2});
    };
    const std::string sun = R"({"id":"e_0000000000000001","components":{"DirectionalLight":{"lux":50000}}},)";
    // Next to a sun, nits was the brightness of the computed sky.
    CHECK(load(sun, R"({"nits":4656})").nits == 0);
    CHECK(load(sun, R"({"nits":4656})").intensity == doctest::Approx(2));
    CHECK(load("", R"({"nits":4656})") == SkyLight{.nits = 4656, .visual_range = 54000});
    CHECK(load(sun, R"({"nits":4656,"environment":"asset:map"})").nits == 4656);
    CHECK(load(sun, R"({"nits":0})").intensity == 0);
    CHECK(load(sun, "{}") == load(sun, R"({"nits":5000})"));  // the default then
    CHECK(load("", "{}").nits == 5000);
    // Cameras kept the exposure that somebody had set.
    const auto camera = [](const std::string& fields) {
        const World w = ok(load_scene(R"({"format":"aether.scene","version":1,"next_id":"e_0000000000000009","entities":[{"id":"e_0000000000000001","components":{"Camera":)" + fields + "}}]}"));
        return w.get<Camera>(EntityId{1})->manual_exposure;
    };
    CHECK(camera(R"({"exposure_ev100":14.4})"));
    CHECK_FALSE(camera(R"({"exposure_ev100":12})"));
    CHECK_FALSE(camera(R"({"exposure_ev100":15,"manual_exposure":false})"));
    CHECK(ok(save_scene(World{})).contains(R"("version":4)"));
}

TEST_CASE("scenes from before version 3 keep their hazier air") {
    const auto load = [](int version, const std::string& entities) {
        return ok(load_scene(R"({"format":"aether.scene","version":)" + std::to_string(version) + R"(,"next_id":"e_0000000000000009","entities":[)" + entities + "]}"));
    };
    const std::string sun = R"({"id":"e_0000000000000001","components":{"DirectionalLight":{}}})";
    const auto sky = [](const std::string& fields) { return R"({"id":"e_0000000000000002","components":{"SkyLight":)" + fields + "}}"; };
    for (const int version : {1, 2}) {
        CAPTURE(version);
        CHECK(load(version, sky(R"({"nits":0})")).get<SkyLight>(EntityId{2})->visual_range == 54000);
        CHECK(load(version, sky(R"({"nits":0,"visual_range":20000})")).get<SkyLight>(EntityId{2})->visual_range == 20000);
        // The sky that a sun makes by itself.
        const World alone = load(version, sun);
        REQUIRE(alone.get<SkyLight>(EntityId{1}));
        CHECK(*alone.get<SkyLight>(EntityId{1}) == SkyLight{.visual_range = 54000});
        CHECK_FALSE(load(version, sun + "," + sky("{}")).get<SkyLight>(EntityId{1}));  // never a second one
        // Saved and loaded again, it stays.
        CHECK(ok(load_scene(ok(save_scene(alone)))).get<SkyLight>(EntityId{1})->visual_range == 54000);
        // What it has kept is not today's default, and so is in the file.
        CHECK(ok(save_scene(alone)).contains(R"("SkyLight":{"visual_range":54000.0})"));
    }
    CHECK_FALSE(load(3, sun).get<SkyLight>(EntityId{1}));
    CHECK(load(3, sky("{}")).get<SkyLight>(EntityId{2})->visual_range == SkyLight{}.visual_range);
    CHECK_FALSE(load(2, R"({"id":"e_0000000000000001","components":{"PointLight":{}}})").get<SkyLight>(EntityId{1}));
}

TEST_CASE("the former default of SkyLight.diffuse becomes today's, and from version 4 on it is a choice") {
    const auto world = [](int version, const std::string& fields) {
        return ok(load_scene(R"({"format":"aether.scene","version":)" + std::to_string(version) + R"(,"next_id":"e_0000000000000009","entities":[{"id":"e_0000000000000001","components":{"SkyLight":)" + fields + "}}]}"));
    };
    const auto diffuse = [&](int version, const std::string& fields) { return world(version, fields).get<SkyLight>(EntityId{1})->diffuse; };
    CHECK(SkyLight{}.diffuse == 1);
    for (const int version : {1, 2, 3}) {
        CAPTURE(version);
        CHECK(diffuse(version, R"({"nits":0,"diffuse":0.75})") == 1);
        CHECK(diffuse(version, R"({"nits":0})") == 1);
        CHECK(diffuse(version, R"({"nits":0,"diffuse":0.5})") == 0.5f);  // somebody's own stays
        CHECK(diffuse(version, R"({"nits":0,"diffuse":0.7500001})") == 0.7500001f);
    }
    CHECK(diffuse(4, R"({"diffuse":0.75})") == 0.75f);
    CHECK(diffuse(4, "{}") == 1);
    CHECK(ok(save_scene(world(3, R"({"diffuse":0.75})"))).contains(R"("SkyLight":{})"));
    CHECK(ok(load_scene(ok(save_scene(world(4, R"({"diffuse":0.75})"))))).get<SkyLight>(EntityId{1})->diffuse == 0.75f);
}

TEST_CASE("wrong format or version") {
    CHECK(has_path(errors(load_scene(R"({"format":"gltf","version":1})")), "format"));
    for (const char* version : {"5", "0", "\"1\"", "1.5", "-1", "null"}) {
        CAPTURE(version);
        const auto all =
            errors(load_scene(std::string(R"({"format":"aether.scene","version":)") + version + "}"));
        CHECK(all.size() == 1);
        CHECK(has_path(all, "version"));
    }
    CHECK(has_path(errors(load_scene(R"({"format":"aether.scene"})")), "version"));
}

TEST_CASE("hostile scenes are refused with exact paths") {
    const auto check = [](const std::string& text, const char* path) {
        CAPTURE(text);
        const auto all = errors(load_scene(text));
        CHECK_MESSAGE(has_path(all, path), path, " vs ", all.front().path, ": ", all.front().message);
    };
    check("[]", "");
    check("{", "");
    check(std::string(100'000, '['), "");
    check(scene_text("", "nope"), "next_id");
    check(R"({"format":"aether.scene","version":1,"next_id":"e_0000000000000001","entities":{}})", "entities");
    check(R"({"format":"aether.scene","version":1,"next_id":"e_0000000000000001","entities":[],"x":1})", "x");
    check(scene_text("5"), "entities[0]");
    check(scene_text("{}"), "entities[0].id");
    check(scene_text(R"({"id":7})"), "entities[0].id");
    check(scene_text("{" + kA + "},{" + kA + "}"), "entities[1].id");
    check(scene_text("{" + kB + "}", "e_0000000000000002"), "entities[0].id");  // would be reissued
    check(scene_text("{" + kA + R"(,"parent":"e_0000000000000009"})"), "entities[0].parent");
    check(scene_text("{" + kA + R"(,"parent":"e_0000000000000001"})"), "entities[0].parent");
    check(scene_text("{" + kA + R"(,"parent":"e_0000000000000002"},{)" + kB + R"(,"parent":"e_0000000000000001"})"),
          "entities[0].parent");
    check(scene_text("{" + kA + R"(,"tags":[]})"), "entities[0].tags");
    check(scene_text("{" + kA + R"(,"components":[]})"), "entities[0].components");
    check(scene_text("{" + kA + R"(,"components":{"Wheel":{}}})"), "entities[0].components.Wheel");
    check(scene_text("{" + kA + R"(,"components":{"Material":{"roughness":9}}})"),
          "entities[0].components.Material.roughness");
    const std::string named = R"(,"components":{"Name":{"value":"a"}}})";
    check(scene_text("{" + kA + named + ",{" + kB + named), "entities[1].components.Name.value");
}

TEST_CASE("all errors are reported at once") {
    const auto all = errors(load_scene(scene_text(
        "{" + kA + R"(,"components":{"Material":{"roughness":9,"metallic":9}}},{"id":"bad"},{)" + kB +
        R"(,"parent":"e_0000000000000009"})")));
    CHECK(all.size() == 4);
    CHECK(has_path(all, "entities[0].components.Material.roughness"));
    CHECK(has_path(all, "entities[0].components.Material.metallic"));
    CHECK(has_path(all, "entities[1].id"));
    CHECK(has_path(all, "entities[2].parent"));

    std::string many;
    for (int i = 0; i < 1000; ++i) many += "5,";
    many.pop_back();
    CHECK(errors(load_scene(scene_text(many))).size() == kMaxErrors);
}

TEST_CASE("the former SkyLight.clouds is read as the share that those clouds covered, and never written") {
    const auto text = [](const std::string& fields) {
        return R"({"format":"aether.scene","version":3,"next_id":"e_0000000000000009","entities":[{"id":"e_0000000000000001","components":{"SkyLight":)" + fields + "}}]}";
    };
    const auto cover = [&](const std::string& fields) { return ok(load_scene(text(fields))).get<SkyLight>(EntityId{1})->cloud_cover; };
    CHECK(cover(R"({"clouds":0.4})") == SkyLight{}.cloud_cover);  // the default then and now
    CHECK(cover(R"({"clouds":0})") == 0);
    CHECK(cover(R"({"clouds":0.5})") == 0.324f);
    CHECK(cover(R"({"clouds":1})") == 0.8021f);
    CHECK(cover("{}") == SkyLight{}.cloud_cover);
    // The default of then was in every file. It is the default of now to the bit, and so is gone with the next save.
    CHECK(ok(save_scene(ok(load_scene(text(R"({"clouds":0.4,"yaw":0.0})"))))).contains(R"("SkyLight":{})"));
    CHECK(cover(R"({"clouds":0.5,"cloud_cover":0.25})") == 0.25f);
    CHECK(ok(load_scene(text(R"({"clouds":0.5,"visual_range":20000})"))).get<SkyLight>(EntityId{1})->visual_range == 20000);
    const std::string saved = ok(save_scene(ok(load_scene(text(R"({"clouds":0.5})")))));
    CHECK(saved.contains("\"cloud_cover\""));
    CHECK_FALSE(saved.contains("\"clouds\""));
    for (const char* wrong : {R"({"clouds":2})", R"({"clouds":-0.1})", R"({"clouds":"many"})"}) {
        CAPTURE(wrong);
        CHECK(errors(load_scene(text(wrong))).size() == 1);
    }
    // There and back, and rising all the way.
    float last = -1;
    for (int i = 0; i <= 100; ++i) {
        const float level = static_cast<float>(i) / 100, share = cloud_share(level);
        CHECK(std::fabs(cloud_level(share) - level) < 1e-4f);
        const float now = cloud_level(static_cast<float>(i) / 100);
        CHECK(now > last);
        last = now;
    }
    CHECK(cloud_level(SkyLight{}.cloud_cover) == 0.4f);
}

TEST_CASE("an over-deep hierarchy in a file is refused quickly") {
    std::string entities;
    for (std::uint64_t i = 1; i <= 50'000; ++i) {
        entities += R"({"id":")" + to_string(EntityId{i}) + "\"";
        if (i < 50'000) entities += R"(,"parent":")" + to_string(EntityId{i + 1}) + "\"";
        entities += "},";
    }
    entities.pop_back();
    const auto all = errors(load_scene(scene_text(entities, "e_00000000000fffff")));
    CHECK(all.front().code == ErrorCode::limit_exceeded);
    CHECK(all.size() == 1);
}

TEST_CASE("damaged files never crash the loader") {
    World world;
    ok(world.create({Name{"a"}, Transform{}, Material{}}));
    ok(world.create({Name{"b"}, SpotLight{}}, EntityId{1}));
    const std::string good = text_of(world);
    std::uint64_t state = 99;
    for (int round = 0; round < 3000; ++round) {
        std::string bad = good;
        for (int i = 0; i <= round % 4; ++i) {
            state = state * 6364136223846793005ull + 1442695040888963407ull;
            bad[(state >> 33) % bad.size()] = "{}[],:\"0919ae-. "[(state >> 20) % 16];
        }
        if (const auto loaded = load_scene(bad)) CHECK(load_scene(text_of(*loaded)));
    }
}
