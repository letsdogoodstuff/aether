// A figure without layers is posed as it was before there were any, to the last bit. It uses nothing that layers brought, so it
// compiles against the engine from before them: that is where the number below is from.

#include <cstdint>
#include <cstring>

#include "../assets/gltf_builder.h"
#include "aether/animation/player.h"
#include "aether/assets/database.h"
#include "aether/assets/scene.h"
#include "figure_gltf.h"

using namespace aether;
using test::ok;

TEST_CASE("a figure without layers is posed as before there were layers, to the last bit") {
    test::TempDir dir;
    Logger logger;
    JobSystem jobs{2};
    const auto db = ok(assets::AssetDatabase::open({.root = dir.path, .cache_dir = {}}, jobs, &logger));
    dir.write("figure.glb", test::figure_glb());
    ok(db->import_now("figure.glb"));
    animation::Library library{[&] { return db.get(); }};
    library.refresh(1);
    animation::Player player{library};
    scene::World world;
    const EntityId id = ok(assets::instantiate(world, *db->model(*db->find("figure.glb")), "figure.glb", "one"));
    scene::Animator a{.clip = "figure.glb#animation/Lean", .events = Json::make_array()};
    std::uint64_t hash = 1469598103934665603ull;  // FNV-1a over the matrices' bytes
    std::size_t matrices = 0;
    const auto steps = [&](int ticks) {
        ok(world.set(id, a));
        for (int i = 0; i < ticks; ++i) {
            player.advance(world, 1.0 / 60);
            player.look(world);
            for (const animation::Figure& figure : player.figures())
                for (const animation::Pose& pose : figure.poses)
                    for (const Mat4& joint : pose.joints) {
                        unsigned char bytes[sizeof(Mat4)];
                        std::memcpy(bytes, joint.m.data(), sizeof bytes);
                        for (const unsigned char byte : bytes) hash = (hash ^ byte) * 1099511628211ull;
                        ++matrices;
                    }
        }
    };
    steps(47);
    a.clip = "figure.glb#animation/Rise";  // over from the lean
    a.blend_time = 0.3f;
    steps(11);
    a.clip = "figure.glb#animation/Lean";  // and back before that is done: three in the blend
    steps(95);
    a.speed = -0.7f;
    a.loop = false;
    steps(120);
    CHECK(matrices == 3 * 273);
    CHECK(hash == 17776234007601736326ull);
}
