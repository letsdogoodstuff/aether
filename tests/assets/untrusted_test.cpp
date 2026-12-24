// Hostile and damaged input: every case must fail with a structured error (or import with a
// warning), never crash. Run under asan.

#include <doctest/doctest.h>

#include <format>
#include <limits>

#include "aether/assets/cooked.h"
#include "aether/assets/import.h"
#include "gltf_builder.h"

using namespace aether;
using namespace aether::assets;
using test::Gltf;
using test::json;
using test::ok;

namespace {

Result<Model> attempt(const test::TempDir& dir, const std::string& name, const ImportLimits& limits = {}) {
    auto bundle = read_source(dir.path, name, limits);
    if (!bundle) return std::unexpected(std::move(bundle.error()));
    return import_source(*bundle, {}, limits);
}
Result<Model> attempt(const std::string& bytes, const ImportLimits& limits = {}, const char* name = "m.gltf") {
    test::TempDir dir;
    dir.write(name, bytes);
    return attempt(dir, name, limits);
}

Gltf triangle() {
    Gltf g;
    test::add_grid(g, test::grid(1));
    return g;
}

// Replaces one field of one element of a top-level array.
void patch(Gltf& g, const char* array, std::size_t index, const char* field, Json value) {
    Json::Array list = *g.doc.find(array)->as_array();
    list[index].set(field, std::move(value));
    g.doc.set(array, Json(list));
}

ErrorCode code_of(const Result<Model>& r) {
    REQUIRE_FALSE(r.has_value());
    return r.error().front().code;
}

}  // namespace

TEST_CASE("every truncation of a GLB and of a JSON file is an error") {
    const std::string glb = triangle().glb();
    for (std::size_t n = 0; n < glb.size(); n += n < 64 ? 1 : 7) CHECK_FALSE(attempt(glb.substr(0, n), {}, "m.glb").has_value());
    const std::string text = triangle().embedded();
    for (std::size_t n = 0; n < text.size(); n += 11) CHECK_FALSE(attempt(text.substr(0, n)).has_value());
    CHECK(attempt(glb, {}, "m.glb").has_value());
    CHECK(attempt(text).has_value());
}

TEST_CASE("truncated external buffers and images") {
    Gltf g = triangle();
    test::TempDir dir;
    dir.write("m.gltf", g.text("m.bin"));
    dir.write("m.bin", g.bin.substr(0, g.bin.size() / 2));
    CHECK_FALSE(attempt(dir, "m.gltf").has_value());

    Gltf textured;
    const std::string image = test::png(4, 4, std::vector<std::uint8_t>(64, 9));
    Json ref = Json::make_object();
    ref.set("uri", "data:image/png;base64," + test::base64(image.substr(0, image.size() / 2)));
    textured.add("images", ref);
    textured.add("textures", json(R"({"source":0})"));
    textured.add("materials", json(R"({"normalTexture":{"index":0}})"));
    CHECK_FALSE(attempt(textured.embedded()).has_value());
}

TEST_CASE("out-of-range references") {
    const auto broken = [](const char* array, std::size_t index, const char* field, Json value) {
        Gltf g = triangle();
        patch(g, array, index, field, std::move(value));
        return attempt(g.embedded()).has_value();
    };
    CHECK_FALSE(broken("accessors", 0, "bufferView", 99));
    CHECK_FALSE(broken("accessors", 0, "count", 1'000'000));
    CHECK_FALSE(broken("accessors", 0, "count", std::uint64_t{1} << 62));
    CHECK_FALSE(broken("accessors", 0, "count", 0));
    CHECK_FALSE(broken("accessors", 0, "byteOffset", std::uint64_t{0} - 8));
    CHECK_FALSE(broken("accessors", 0, "type", "MAT4"));
    CHECK_FALSE(broken("accessors", 3, "componentType", 5126));  // float indices
    CHECK_FALSE(broken("accessors", 3, "count", 5));             // not a multiple of 3
    CHECK_FALSE(broken("bufferViews", 0, "byteLength", 1'000'000));
    CHECK_FALSE(broken("bufferViews", 0, "byteOffset", std::uint64_t{0} - 4));
    CHECK_FALSE(broken("bufferViews", 0, "byteStride", 2));
    CHECK_FALSE(broken("bufferViews", 0, "buffer", 7));
    CHECK_FALSE(broken("nodes", 0, "mesh", 5));
    CHECK_FALSE(broken("nodes", 0, "children", json("[9]")));
    CHECK_FALSE(broken("nodes", 0, "camera", 0));

    Gltf bad_index;
    test::Grid grid = test::grid(1);
    grid.indices[0] = 1000;
    test::add_grid(bad_index, grid);
    CHECK_FALSE(attempt(bad_index.embedded()).has_value());

    Gltf bad_position;
    grid = test::grid(1);
    grid.positions[0] = std::numeric_limits<float>::quiet_NaN();
    test::add_grid(bad_position, grid);
    CHECK_FALSE(attempt(bad_position.embedded()).has_value());

    Gltf nan_normal;
    grid = test::grid(1);
    grid.normals[1] = std::numeric_limits<float>::infinity();
    test::add_grid(nan_normal, grid);
    const Model repaired = ok(attempt(nan_normal.embedded()));
    CHECK(repaired.warnings.at(0).code == "non_finite_attribute");

    Gltf material = triangle();
    Json::Array meshes = *material.doc.find("meshes")->as_array();
    Json::Array primitives = *meshes[0].find("primitives")->as_array();
    primitives[0].set("material", 3);
    meshes[0].set("primitives", Json(primitives));
    material.doc.set("meshes", Json(meshes));
    CHECK_FALSE(attempt(material.embedded()).has_value());

    Gltf texture;
    texture.add("materials", json(R"({"normalTexture":{"index":2}})"));
    CHECK_FALSE(attempt(texture.embedded()).has_value());

    Gltf sparse = triangle();
    const std::uint32_t at = 100;
    const float value[3] = {};
    Json s = json(R"({"count":1,"indices":{"componentType":5125},"values":{}})");
    Json indices = *s.find("indices");
    indices.set("bufferView", sparse.view(&at, 4));
    s.set("indices", indices);
    Json values = *s.find("values");
    values.set("bufferView", sparse.view(value, 12));
    s.set("values", values);
    patch(sparse, "accessors", 0, "sparse", s);
    CHECK_FALSE(attempt(sparse.embedded()).has_value());
}

TEST_CASE("cyclic, shared and over-deep node graphs") {
    for (const char* nodes : {R"([{"children":[0]}])", R"([{"children":[1]},{"children":[0]}])",
                              R"([{"children":[2]},{"children":[2]},{}])", R"([{},{"children":[2]},{"children":[1]}])",
                              R"([{"children":[1,1]},{}])"}) {
        Gltf g;
        g.doc.set("nodes", json(nodes));
        CAPTURE(nodes);
        CHECK_FALSE(attempt(g.embedded()).has_value());
    }
    Gltf deep;
    for (int i = 0; i < 1000; ++i) {
        deep.add("nodes", i < 999 ? json(std::format(R"({{"children":[{}]}})", i + 1)) : json("{}"));
    }
    CHECK(code_of(attempt(deep.embedded())) == ErrorCode::limit_exceeded);
}

TEST_CASE("oversized input") {
    ImportLimits small;
    small.max_source_bytes = 100;
    CHECK(code_of(attempt(triangle().embedded(), small)) == ErrorCode::limit_exceeded);

    ImportLimits total;
    total.max_total_bytes = 64;
    Gltf g = triangle();
    test::TempDir dir;
    dir.write("m.gltf", g.text("m.bin"));
    dir.write("m.bin", g.bin);
    CHECK(code_of(attempt(dir, "m.gltf", total)) == ErrorCode::limit_exceeded);

    // One small buffer used by many primitives expands past the decode budget.
    Gltf bomb;
    test::add_grid(bomb, test::grid(16));
    Json::Array meshes = *bomb.doc.find("meshes")->as_array();
    const Json primitive = meshes[0].find("primitives")->as_array()->at(0);
    meshes[0].set("primitives", Json(Json::Array(500, primitive)));
    bomb.doc.set("meshes", Json(meshes));
    ImportLimits budget;
    budget.max_decoded_bytes = 1 << 20;
    CHECK(code_of(attempt(bomb.embedded(), budget)) == ErrorCode::limit_exceeded);

    ImportLimits items;
    items.max_items = 3;
    CHECK(code_of(attempt(triangle().embedded(), items)) == ErrorCode::limit_exceeded);

    // A PNG header claiming 60000 x 60000 must be refused before anything is allocated.
    std::string image = test::png(1, 1, {1, 2, 3, 4});
    for (const std::size_t at : {std::size_t{16}, std::size_t{20}}) {
        image[at] = 0, image[at + 1] = 0, image[at + 2] = static_cast<char>(0xEA), image[at + 3] = 0x60;
    }
    test::TempDir images;
    images.write("huge.png", image);
    CHECK(code_of(attempt(images, "huge.png")) == ErrorCode::limit_exceeded);

    ImportLimits pixels;
    pixels.max_texture_bytes = 16;
    images.write("small.png", test::png(8, 8, std::vector<std::uint8_t>(256, 1)));
    CHECK(code_of(attempt(images, "small.png", pixels)) == ErrorCode::limit_exceeded);

    const std::string deep = R"({"asset":{"version":"2.0"},"extras":)" + std::string(100'000, '[') + std::string(100'000, ']') + "}";
    CHECK_FALSE(attempt(deep).has_value());
}

TEST_CASE("paths cannot leave the asset root") {
    test::TempDir outside;
    outside.write("secret.bin", std::string(1024, 's'));
    test::TempDir dir;
    std::filesystem::create_symlink(outside.path / "secret.bin", dir.path / "link.bin");
    std::filesystem::create_directory_symlink(outside.path, dir.path / "linked");
    const std::string escape = "../" + outside.path.filename().string() + "/secret.bin";
    const std::string absolute = (outside.path / "secret.bin").string();
    for (const std::string& uri : {escape, absolute, std::string("link.bin"), std::string("linked/secret.bin"),
                                   "file://" + absolute, std::string("http://example.invalid/a.bin"),
                                   std::string("%2e%2e/%2e%2e/etc/passwd"), std::string("a/../../x.bin"),
                                   std::string("..%2f..%2fetc%2fpasswd"), std::string("a%00b")}) {
        Gltf g = triangle();
        dir.write("m.gltf", g.text(uri));
        CAPTURE(uri);
        const auto r = attempt(dir, "m.gltf");
        CHECK(code_of(r) == ErrorCode::permission_denied);
    }
    CHECK(code_of(attempt(dir, "../x.gltf")) == ErrorCode::permission_denied);
    CHECK(code_of(attempt(dir, "/etc/hosts.gltf")) == ErrorCode::permission_denied);
    std::filesystem::create_symlink(outside.path / "secret.bin", dir.path / "s.png");
    CHECK(code_of(attempt(dir, "s.png")) == ErrorCode::permission_denied);
    // A missing file is reported, with the names a watcher should wait for.
    Gltf g = triangle();
    dir.write("m.gltf", g.text("later.bin"));
    std::vector<std::string> referenced;
    CHECK_FALSE(read_source(dir.path, "m.gltf", {}, &referenced).has_value());
    CHECK(referenced == std::vector<std::string>{"later.bin"});
}

TEST_CASE("unsupported required extensions fail by name; broken documents fail") {
    Gltf g = triangle();
    g.doc.set("extensionsUsed", json(R"(["KHR_draco_mesh_compression","VENDOR_thing"])"));
    g.doc.set("extensionsRequired", json(R"(["KHR_draco_mesh_compression","VENDOR_thing"])"));
    const auto r = attempt(g.embedded());
    CHECK(code_of(r) == ErrorCode::capability_missing);
    CHECK(r.error().size() == 2);

    for (const char* text : {"", "{}", "[]", "null", R"({"asset":{"version":"1.0"}})", R"({"asset":5})",
                             R"({"asset":{"version":"2.0"},"nodes":5})", R"({"asset":{"version":"2.0"},"buffers":[{}]})",
                             R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":4,"uri":"data:,AAAA"}]})",
                             R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":4,"uri":"data:;base64,!!!!"}]})",
                             R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":400,"uri":"data:;base64,AAAA"}]})"}) {
        CAPTURE(text);
        const auto result = attempt(text);
        // An empty document with an asset version is legal glTF.
        CHECK_FALSE(result.has_value());
    }
}

TEST_CASE("the cooked reader rejects damage, and bad indices behind a good checksum") {
    Gltf g;
    test::add_grid(g, test::grid(8));
    const Model model = ok(attempt(g.embedded()));
    const std::string cooked(std::string_view(write_cooked(model, "key")));
    for (std::size_t n = 0; n < cooked.size(); n += n < 64 ? 1 : 97) CHECK_FALSE(read_cooked(cooked.substr(0, n)).has_value());
    for (std::size_t at = 0; at < cooked.size(); at += 53) {
        std::string damaged = cooked;
        damaged[at] = static_cast<char>(damaged[at] ^ 0x40);
        CHECK_FALSE(read_cooked(damaged).has_value());
    }
    CHECK_FALSE(read_cooked(cooked + "x").has_value());

    const auto rejected = [&](auto&& change) {
        Model copy = model;
        change(copy);
        return !read_cooked(write_cooked(copy, "key")).has_value();
    };
    CHECK(rejected([](Model& m) { m.meshes[0].indices[0] = 1'000'000; }));
    CHECK(rejected([](Model& m) { m.meshes[0].normals.pop_back(); }));
    CHECK(rejected([](Model& m) { m.meshes[0].meshlets[0].triangle_count = 500; }));
    CHECK(rejected([](Model& m) { m.meshes[0].meshlet_triangles[0] = 255; }));
    CHECK(rejected([](Model& m) { m.meshes[0].submeshes[0].lods[0].index_offset = 0xFFFFFFFF; }));
    CHECK(rejected([](Model& m) { m.meshes[0].submeshes[0].material = 4; }));
    CHECK(rejected([](Model& m) { m.meshes[0].submeshes[0].lods.clear(); }));
    CHECK(rejected([](Model& m) { m.nodes[0].parent = 0; }));
    CHECK(rejected([](Model& m) { m.nodes[0].mesh = 9; }));
    CHECK(rejected([](Model& m) { m.textures.push_back({}); }));
    CHECK_FALSE(rejected([](Model&) {}));
}
