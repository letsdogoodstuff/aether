// Official Khronos models (tests/assets/fetch_samples.sh). Skipped when they have not been downloaded.

#include <doctest/doctest.h>

#include <cmath>
#include <cstdio>

#include "aether/assets/cooked.h"
#include "aether/assets/import.h"
#include "aether/assets/scene.h"
#include "gltf_builder.h"

using namespace aether;
using namespace aether::assets;
using test::ok;

namespace {

const std::filesystem::path kRoot = std::filesystem::path(AETHER_SOURCE_DIR) / ".cache/gltf-samples";
constexpr std::string_view kMissing = "the samples are not downloaded; run tests/assets/fetch_samples.sh";

struct Sample {
    const char* path;
    std::size_t meshes, triangles, textures_at_least;
    std::size_t entities = 0;  // that it makes; 0: one per node and the root, as every model without a skin
};

}  // namespace

namespace {

// One CTest entry per case (tests.cmake), so that each stays near a minute under TSan.
void check_samples(std::initializer_list<Sample> samples) {
    if (!std::filesystem::exists(kRoot)) return test::skip(kMissing);
    JobSystem jobs;
    for (const Sample& sample : samples) {
        CAPTURE(sample.path);
        const Model model = ok(import_source(ok(read_source(kRoot, sample.path)), {}, {}, &jobs));
        std::size_t triangles = 0, proxies = 0;
        for (const MeshData& mesh : model.meshes) triangles += mesh.triangles(), proxies += mesh.ray_triangles();
        std::printf("%s: %zu meshes, %zu triangles, %zu ray, %zu materials, %zu textures, %zu lights, %zu warnings\n",
                    sample.path, model.meshes.size(), triangles, proxies, model.materials.size(), model.textures.size(),
                    model.lights.size(), model.warnings.size());
        for (const Warning& w : model.warnings) std::printf("  warning %s: %s (%s)\n", w.code.c_str(), w.message.c_str(), w.path.c_str());
        if (sample.meshes) CHECK(model.meshes.size() == sample.meshes);
        if (sample.triangles) CHECK(triangles == sample.triangles);
        CHECK(model.textures.size() >= sample.textures_at_least);
        CHECK(proxies <= triangles);
        CHECK(check_model(model).has_value());
        CHECK(ok(read_cooked(write_cooked(model, "k"))).model == model);
        scene::World world;
        const EntityId root = ok(instantiate(world, model, sample.path, "root"));
        CHECK(world.size() == (sample.entities != 0 ? sample.entities : model.nodes.size() + 1));
        const std::string_view path = sample.path;
        if (path.starts_with("Fox")) {
            CHECK(model.skins.size() == 1);
            CHECK(model.animations.size() == 3);
            CHECK(model.meshes[0].joints.size() == model.meshes[0].positions.size());
            // 24 joints and an empty node above them, whose places the Animator's poses hold, and the node with the mesh.
            CHECK(model.nodes.size() == 26);
            CHECK(model.skins[0].joints.size() == 24);
            CHECK(world.get<scene::Animator>(root) != nullptr);
            const auto fox = world.find_path("/root/fox");
            REQUIRE(fox.has_value());
            CHECK(world.get<scene::MeshRenderer>(*fox) != nullptr);
            CHECK(world.get<scene::Socket>(*fox) == nullptr);
        }
        if (path.starts_with("LightsPunctualLamp")) CHECK_FALSE(model.lights.empty());
        if (path.starts_with("EmissiveStrengthTest")) {
            float peak = 0;
            for (const MaterialData& m : model.materials) peak = std::max(peak, m.emissive_nits);
            CHECK(peak == doctest::Approx(14400));  // factor 0.9 x strength 16 x 1000 nits
        }
    }
}

}  // namespace

// Triangle counts are the source files' own (sum of index counts / 3 per mesh).
TEST_CASE("samples small: import, instantiate and round-trip") {
    check_samples({{"BoxTextured/glTF-Binary/BoxTextured.glb", 1, 12, 1},
                   {"NormalTangentMirrorTest/glTF-Binary/NormalTangentMirrorTest.glb", 0, 0, 3},
                   {"AlphaBlendModeTest/glTF-Binary/AlphaBlendModeTest.glb", 0, 0, 3},
                   {"EmissiveStrengthTest/glTF-Binary/EmissiveStrengthTest.glb", 0, 0, 0},
                   {"TextureSettingsTest/glTF-Binary/TextureSettingsTest.glb", 0, 0, 1},
                   {"Fox/glTF-Binary/Fox.glb", 1, 576, 1, 2}});
}
TEST_CASE("samples medium: import, instantiate and round-trip") {
    check_samples({{"DamagedHelmet/glTF-Binary/DamagedHelmet.glb", 1, 15452, 5},
                   {"Lantern/glTF-Binary/Lantern.glb", 3, 5394, 4},
                   {"LightsPunctualLamp/glTF-Binary/LightsPunctualLamp.glb", 0, 0, 1}});
}
TEST_CASE("samples flight: import, instantiate and round-trip") {
    check_samples({{"FlightHelmet/glTF/FlightHelmet.gltf", 0, 0, 10}});
}

// This model ships tangents made by its authoring tool. Removing them and generating our own must give
// the same frames, which fixes the V direction and the handedness sign, including mirrored UVs.
TEST_CASE("samples tangents: generated ones agree with the ones a sample ships") {
    const char* path = "NormalTangentMirrorTest/glTF-Binary/NormalTangentMirrorTest.glb";
    if (!std::filesystem::exists(kRoot)) return test::skip(kMissing);
    const SourceBundle shipped = ok(read_source(kRoot, path));
    SourceBundle stripped = shipped;
    // Same length, so the GLB framing stays valid: the attribute simply stops being TANGENT.
    for (std::size_t at = stripped.bytes.find("\"TANGENT\""); at != std::string::npos; at = stripped.bytes.find("\"TANGENT\"", at)) {
        stripped.bytes.replace(at, 9, "\"_IGNORE\"");
    }
    REQUIRE(stripped.bytes != shipped.bytes);
    const Model a = ok(import_source(shipped));
    const Model b = ok(import_source(stripped));
    std::size_t compared = 0, agree = 0, mirrored = 0;
    for (std::size_t m = 0; m < a.meshes.size(); ++m) {
        const MeshData& x = a.meshes[m];
        const MeshData& y = b.meshes[m];
        for (std::size_t i = 0; i < y.positions.size(); ++i) {
            for (std::size_t j = 0; j < x.positions.size(); ++j) {
                if (x.positions[j] != y.positions[i] || x.uv0[j] != y.uv0[i] || x.normals[j] != y.normals[i]) continue;
                const Float4 &s = x.tangents[j], &g = y.tangents[i];
                ++compared;
                mirrored += s[3] < 0;
                agree += s[3] == g[3] && s[0] * g[0] + s[1] * g[1] + s[2] * g[2] > 0.95f;
                break;
            }
        }
    }
    std::printf("tangents: %zu of %zu vertices agree (%zu mirrored)\n", agree, compared, mirrored);
    REQUIRE(compared > 100);
    CHECK(mirrored > 0);
    CHECK(static_cast<double>(agree) > 0.95 * static_cast<double>(compared));
}
