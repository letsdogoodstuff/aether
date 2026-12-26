#include "figure_gltf.h"

#include "../assets/gltf_builder.h"

namespace test {

std::string figure_glb() {
    Gltf g;
    const auto box = [&](const char* name, bool skin) {
        std::vector<float> p, n;
        std::vector<std::uint16_t> joints;
        std::vector<float> weights;
        const std::vector<std::uint16_t> indices{0, 1, 2, 2, 1, 3, 2, 3, 4, 4, 3, 5};
        for (const float y : {0.0f, 1.0f, 2.0f})
            for (const float x : {-0.1f, 0.1f}) {
                p.insert(p.end(), {x, skin ? y : y * 0.25f, 0});
                n.insert(n.end(), {0, 0, 1});
                joints.insert(joints.end(), {0, 1, 0, 0});
                weights.insert(weights.end(), {y == 0 ? 1.0f : y == 1 ? 0.5f : 0.0f, y == 0 ? 0.0f : y == 1 ? 0.5f : 1.0f, 0, 0});
            }
        Json attributes = Json::make_object();
        attributes.set("POSITION", g.accessor(p, "VEC3", 3)).set("NORMAL", g.accessor(n, "VEC3", 3));
        if (skin) attributes.set("JOINTS_0", g.accessor(joints, "VEC4", 4)).set("WEIGHTS_0", g.accessor(weights, "VEC4", 4));
        Json primitive = Json::make_object();
        primitive.set("attributes", std::move(attributes)).set("indices", g.accessor(indices, "SCALAR", 1));
        Json mesh = Json::make_object();
        mesh.set("name", name).set("primitives", Json(Json::Array{primitive}));
        g.add("meshes", std::move(mesh));
    };
    box("body", true);
    box("sword", false);
    g.add("nodes", json(R"({"name":"rig","children":[1,3]})"));
    g.add("nodes", json(R"({"name":"arm","children":[2]})"));
    g.add("nodes", json(R"({"name":"hand","translation":[0,1,0],"children":[4]})"));
    g.add("nodes", json(R"({"name":"body","mesh":0,"skin":0})"));
    g.add("nodes", json(R"({"name":"sword","mesh":1,"translation":[0,1,0]})"));
    g.add("scenes", json(R"({"nodes":[0]})"));
    std::vector<float> back(32, 0.0f);
    for (std::size_t j = 0; j < 2; ++j)
        for (std::size_t i = 0; i < 4; ++i) back[j * 16 + i * 5] = 1;
    back[16 + 13] = -1;
    Json skin = json(R"({"name":"skin","joints":[1,2]})");
    skin.set("inverseBindMatrices", g.accessor(back, "MAT4", 16));
    g.add("skins", std::move(skin));
    const auto times = g.accessor(std::vector<float>{0, 1}, "SCALAR", 1);
    const auto clip = [&](const char* name, const char* path, const std::vector<float>& values, const char* type, int width) {
        Json sampler = Json::make_object();
        sampler.set("input", times).set("output", g.accessor(values, type, width));
        Json animation = json(std::string(R"({"name":")") + name + R"(","channels":[{"sampler":0,"target":{"node":1,"path":")" + path + R"("}}]})");
        animation.set("samplers", Json(Json::Array{sampler}));
        g.add("animations", std::move(animation));
    };
    const float h = 0.70710678f;
    clip("Lean", "rotation", {0, 0, 0, 1, 0, 0, h, h}, "VEC4", 4);  // over to -X, by 90 degrees in a second
    clip("Rise", "translation", {0, 0, 0, 0, 1, 0}, "VEC3", 3);
    return g.glb();
}

std::string walker_glb() {
    Gltf g;
    const auto box = [&](const char* name, bool skin) {
        const std::vector<float> p{-0.05f, 0, 0, 0.05f, 0, 0, 0, 0.1f, 0}, n{0, 0, 1, 0, 0, 1, 0, 0, 1};
        Json attributes = Json::make_object();
        attributes.set("POSITION", g.accessor(p, "VEC3", 3)).set("NORMAL", g.accessor(n, "VEC3", 3));
        if (skin)
            attributes.set("JOINTS_0", g.accessor(std::vector<std::uint16_t>{0, 1, 2, 3, 1, 2, 3, 0, 2, 3, 0, 1}, "VEC4", 4))
                .set("WEIGHTS_0", g.accessor(std::vector<float>{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0}, "VEC4", 4));
        Json primitive = Json::make_object();
        primitive.set("attributes", std::move(attributes)).set("indices", g.accessor(std::vector<std::uint16_t>{0, 1, 2}, "SCALAR", 1));
        Json mesh = Json::make_object();
        mesh.set("name", name).set("primitives", Json(Json::Array{primitive}));
        g.add("meshes", std::move(mesh));
    };
    box("body", true);
    box("blade", false);
    g.add("nodes", json(R"({"name":"rig","children":[1,5]})"));
    g.add("nodes", json(R"({"name":"hips","translation":[0,1,0],"children":[2,4]})"));
    g.add("nodes", json(R"({"name":"spine","translation":[0,0.5,0],"children":[3]})"));
    g.add("nodes", json(R"({"name":"arm","translation":[0.3,0.5,0],"children":[6]})"));
    g.add("nodes", json(R"({"name":"leg","translation":[0.2,-0.5,0]})"));
    g.add("nodes", json(R"({"name":"body","mesh":0,"skin":0})"));
    g.add("nodes", json(R"({"name":"blade","mesh":1})"));
    g.add("scenes", json(R"({"nodes":[0]})"));
    std::vector<float> back(64, 0.0f);
    for (std::size_t j = 0; j < 4; ++j)
        for (std::size_t i = 0; i < 4; ++i) back[j * 16 + i * 5] = 1;
    Json skin = json(R"({"name":"skin","joints":[1,2,3,4]})");
    skin.set("inverseBindMatrices", g.accessor(back, "MAT4", 16));
    g.add("skins", std::move(skin));
    const auto times = g.accessor(std::vector<float>{0, 1}, "SCALAR", 1);
    struct Move {
        int node;
        std::vector<float> from_to;
    };
    const auto clip = [&](const char* name, const std::vector<Move>& moves) {
        Json animation = Json::make_object(), samplers = Json::make_array(), channels = Json::make_array();
        for (std::size_t i = 0; i < moves.size(); ++i) {
            Json sampler = Json::make_object();
            sampler.set("input", times).set("output", g.accessor(moves[i].from_to, "VEC3", 3));
            samplers.push(std::move(sampler));
            channels.push(json(R"({"sampler":)" + std::to_string(i) + R"(,"target":{"node":)" + std::to_string(moves[i].node) + R"(,"path":"translation"}})"));
        }
        animation.set("name", name).set("samplers", std::move(samplers)).set("channels", std::move(channels));
        g.add("animations", std::move(animation));
    };
    clip("Walk", {{4, {0.2f, -0.5f, 0, 1.2f, -0.5f, 0}}, {2, {0, 0.5f, 0.1f, 0, 0.5f, 0.1f}}});
    clip("Attack", {{3, {0.3f, 0.5f, 0, 0.3f, 1.5f, 0}}, {2, {0, 0.5f, 0, 0, 0.5f, 0}}, {4, {5, -0.5f, 0, 5, -0.5f, 0}}});
    clip("Breathe", {{2, {0, 0.7f, 0, 0, 0.9f, 0}}});
    return g.glb();
}

}  // namespace test
