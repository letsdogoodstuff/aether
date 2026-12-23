#include <filesystem>
#include <unistd.h>

#include "aether/platform/files.h"
#include "aether/scene/diff.h"
#include "aether/scene/schema.h"
#include "aether/scene/serialize.h"
#include "support.h"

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
    const auto file = std::filesystem::temp_directory_path() / ("aether-scene-" + std::to_string(::getpid()));
    ok(platform::write_file_atomic(file, text_of(world)));
    CHECK(ok(load_scene(ok(platform::read_file(file)))).find_path("/a"));
    std::filesystem::remove(file);
}

TEST_CASE("absent fields take defaults") {
    const World world = ok(load_scene(scene_text("{" + kA + R"(,"components":{"PointLight":{"lumens":5}}})")));
    CHECK(world.get<PointLight>(EntityId{1})->range == PointLight{}.range);
}

TEST_CASE("wrong format or version") {
    CHECK(has_path(errors(load_scene(R"({"format":"gltf","version":1})")), "format"));
    for (const char* version : {"2", "0", "\"1\"", "1.5", "-1", "null"}) {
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
