#include "aether/animation/animation.h"

#include <doctest/doctest.h>

#include <cmath>
#include <numbers>

#include "aether/assets/scene.h"
#include "aether/assets/types.h"
#include "support.h"

using namespace aether;
using namespace aether::animation;
using test::ok;

namespace {

constexpr float kQuarter = std::numbers::pi_v<float> / 2;

// An arm of three bones along +X, each 1 m from the last, below a node that turns the whole by 90 degrees about +Z, and a hat
// on a node that no skin names.
assets::Model arm() {
    assets::Model m;
    const float h = std::sqrt(0.5f);
    m.nodes.push_back({.name = "rig", .local = {.rotation = {0, 0, h, h}}});
    m.nodes.push_back({.name = "shoulder", .parent = 0});
    m.nodes.push_back({.name = "hat", .parent = 0, .local = {.position = {0, 5, 0}}});
    m.nodes.push_back({.name = "elbow", .parent = 1, .local = {.position = {1, 0, 0}}});
    m.nodes.push_back({.name = "hand", .parent = 3, .local = {.position = {1, 0, 0}}});
    assets::SkinData skin{.name = "skin", .joints = {4, 1, 3}};
    for (const float x : {-2.0f, 0.0f, -1.0f}) {
        Mat4 back;
        back.m[12] = x;
        skin.inverse_bind.push_back(back);
    }
    m.skins.push_back(std::move(skin));
    return m;
}

assets::AnimationData clip(std::string name, assets::AnimationChannel channel) {
    assets::AnimationData out{.name = std::move(name)};
    out.channels.push_back(std::move(channel));
    return out;
}
std::vector<float> turn(float angle) { return {0, 0, std::sin(angle / 2), std::cos(angle / 2)}; }

// The elbow bends by 90 degrees within a second.
assets::AnimationData bend(std::uint32_t node = 3) {
    assets::AnimationChannel c{.node = node, .path = assets::ChannelPath::rotation, .times = {0, 1}};
    for (const float a : {0.0f, kQuarter})
        for (const float v : turn(a)) c.values.push_back(v);
    return clip("bend", std::move(c));
}

Vec3 place(const Rig& rig, const std::vector<Mat4>& pose, std::string_view joint) {
    return transform_point(pose[rig.find(joint).value()], {0, 0, 0});
}
void near(Vec3 a, Vec3 b, double within = 2e-3) {
    CAPTURE(a.x); CAPTURE(a.y); CAPTURE(a.z);
    CHECK(std::fabs(a.x - b.x) < within);
    CHECK(std::fabs(a.y - b.y) < within);
    CHECK(std::fabs(a.z - b.z) < within);
}

}  // namespace

TEST_CASE("a rig holds the joints and what is above them") {
    const assets::Model m = arm();
    const auto rig = ok(Rig::create(m));
    REQUIRE(rig->size() == 4);
    CHECK_FALSE(rig->find("hat").has_value());
    CHECK_FALSE(rig->of_node(2).has_value());
    CHECK(rig->name(rig->of_node(4).value()) == "hand");
    // The turned root applies: the arm points up.
    near(transform_point(rig->rest()[*rig->find("hand")], {0, 0, 0}), {0, 2, 0}, 1e-6);
    REQUIRE(rig->skins().size() == 1);
    CHECK(rig->skins()[0].joints == std::vector<std::uint32_t>{*rig->find("hand"), *rig->find("shoulder"), *rig->find("elbow")});

    assets::Model still = m;
    still.skins.clear();
    CHECK(test::errors(Rig::create(still)).front().code == ErrorCode::not_found);
    // Clips alone make one too: a door, a windmill.
    still.animations.push_back(bend(2));
    const auto hat = ok(Rig::create(still));
    CHECK(hat->size() == 2);
    CHECK(hat->find("hat").has_value());
}

TEST_CASE("no layer shows the pose in the file") {
    const auto rig = ok(Rig::create(arm()));
    std::vector<Mat4> pose;
    Poser().pose(*rig, {}, pose);
    REQUIRE(pose.size() == rig->size());
    for (std::size_t j = 0; j < pose.size(); ++j)
        for (std::size_t i = 0; i < 16; ++i) CHECK(pose[j].m[i] == doctest::Approx(rig->rest()[j].m[i]).epsilon(1e-5));
}

TEST_CASE("a clip repeats or stays at its end") {
    assets::Model m = arm();
    m.animations.push_back(bend());
    const auto rig = ok(Rig::create(m));
    const auto clip = ok(Clip::create(*rig, m, 0));
    CHECK(clip->name() == "bend");
    CHECK(clip->seconds() == 1);
    CHECK(clip->lost_joints() == 0);
    Poser poser;
    std::vector<Mat4> pose;
    const auto hand = [&](double seconds, bool loop) {
        poser.pose(*rig, std::array{Layer{.clip = clip, .seconds = seconds, .loop = loop}}, pose);
        return place(*rig, pose, "hand");
    };
    const float s = std::sin(kQuarter / 2), c = std::cos(kQuarter / 2);
    near(hand(0, true), {0, 2, 0});
    near(hand(0.5, true), {-s, 1 + c, 0});
    near(hand(1000000.5, true), {-s, 1 + c, 0});  // eleven days in
    near(hand(-0.5, true), {-s, 1 + c, 0});
    near(hand(1, false), {-1, 1, 0});
    near(hand(7, false), {-1, 1, 0});
    near(hand(-7, false), {0, 2, 0});
}

TEST_CASE("the same time gives the same pose, however it was reached") {
    assets::Model m = arm();
    m.animations.push_back(bend());
    const auto rig = ok(Rig::create(m));
    const auto clip = ok(Clip::create(*rig, m, 0));
    Poser forward;
    std::vector<Mat4> a, b;
    for (int i = 0; i <= 200; ++i) {
        const std::array layers{Layer{.clip = clip, .seconds = i / 60.0}};
        forward.pose(*rig, layers, a);
        Poser().pose(*rig, layers, b);
        CHECK(a == b);
    }
}

TEST_CASE("a layer covers those before it by its weight") {
    assets::Model m = arm();
    m.animations.push_back(bend());
    m.animations.push_back(clip("away", {.node = 1, .path = assets::ChannelPath::translation, .times = {0}, .values = {0, 0, 4}}));
    const auto rig = ok(Rig::create(m));
    const auto bent = ok(Clip::create(*rig, m, 0)), away = ok(Clip::create(*rig, m, 1));
    CHECK(away->seconds() == 0);
    std::vector<Mat4> pose;
    Poser poser;
    const auto hand = [&](std::vector<Layer> layers) {
        poser.pose(*rig, layers, pose);
        return place(*rig, pose, "hand");
    };
    const Layer first{.clip = bent, .seconds = 1, .loop = false};
    near(hand({first, {.clip = away, .weight = 0}}), {-1, 1, 0});
    near(hand({first, {.clip = away, .weight = 1}}), {0, 2, 4});
    near(hand({{.clip = away, .weight = 0.25f}}), {0, 2, 1});  // the rest shows the rest pose
    near(hand({first, {.clip = away}, {.weight = 0.5f}}), {0, 2, 2});  // a layer without a clip is the rest pose
    // Between two turns the elbow turns half as far.
    const Vec3 half = hand({first, {.clip = away, .weight = 0.5f}});
    CHECK(half.z == doctest::Approx(2).epsilon(1e-3));
    near({half.x, half.y, 0}, {-std::sin(kQuarter / 2), 1 + std::cos(kQuarter / 2), 0});
}

TEST_CASE("steps hold and curves bend") {
    assets::Model m = arm();
    m.animations.push_back(clip("step", {.node = 1, .path = assets::ChannelPath::translation, .interpolation = assets::Interpolation::step,
                                         .times = {1, 2, 3}, .values = {0, 0, 0, 0, 0, 1, 0, 0, 2}}));
    // Hermite from 0 to 1 with flat ends: 3t^2 - 2t^3.
    m.animations.push_back(clip("curve", {.node = 1, .path = assets::ChannelPath::translation, .interpolation = assets::Interpolation::cubic,
                                          .times = {0, 2}, .values = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0}}));
    const auto rig = ok(Rig::create(m));
    std::vector<Mat4> pose;
    const auto z = [&](std::size_t index, double seconds) {
        Poser().pose(*rig, std::array{Layer{.clip = ok(Clip::create(*rig, m, index)), .seconds = seconds, .loop = false}}, pose);
        return static_cast<double>(place(*rig, pose, "shoulder").z);
    };
    CHECK(ok(Clip::create(*rig, m, 0))->seconds() == 2);  // from its first key
    CHECK(z(0, 0.0) == doctest::Approx(0));
    CHECK(z(0, 0.99) == doctest::Approx(0));
    CHECK(z(0, 1.01) == doctest::Approx(1));
    CHECK(z(0, 1.99) == doctest::Approx(1));
    CHECK(z(0, 2.0) == doctest::Approx(2));
    for (const double t : {0.1, 0.25, 0.5, 0.8}) CHECK(std::fabs(z(1, t * 2) - (3 * t * t - 2 * t * t * t)) < 1e-3);
}

TEST_CASE("a clip from another file moves joints of the same name") {
    const auto rig = ok(Rig::create(arm()));
    assets::Model other;  // longer bones, another order, and one joint more
    other.nodes.push_back({.name = "elbow", .local = {.position = {3, 0, 0}}});
    other.nodes.push_back({.name = "tail"});
    other.animations.push_back(bend(0));
    other.animations[0].channels.push_back({.node = 1, .path = assets::ChannelPath::translation, .times = {0, 1}, .values = {0, 0, 0, 1, 1, 1}});
    other.animations[0].channels.push_back({.node = 0, .path = assets::ChannelPath::translation, .times = {0, 1}, .values = {3, 0, 0, 3, 0, 0}});
    other.animations.push_back(clip("wag", {.node = 1, .path = assets::ChannelPath::translation, .times = {0, 1}, .values = {0, 0, 0, 1, 1, 1}}));
    const auto clip = ok(Clip::create(*rig, other, 0));
    CHECK(clip->lost_joints() == 1);
    std::vector<Mat4> pose;
    Poser().pose(*rig, std::array{Layer{.clip = clip, .seconds = 1, .loop = false}}, pose);
    near(place(*rig, pose, "hand"), {-1, 1, 0});  // bent, with its own proportions
    CHECK(test::errors(Clip::create(*rig, other, 1)).front().code == ErrorCode::not_found);
    CHECK(test::errors(Clip::create(*rig, other, 9)).front().code == ErrorCode::not_found);
}

TEST_CASE("a figure is placed with its meshes, and sockets for what its joints carry") {
    assets::Model m = arm();
    m.meshes.push_back({.name = "body"});
    m.meshes.push_back({.name = "sword"});
    m.nodes.push_back({.name = "body", .parent = 0, .mesh = 0, .skin = 0});
    m.nodes.push_back({.name = "sword", .parent = 4, .local = {.position = {0, 0, 1}}, .mesh = 1});
    scene::World world;
    const EntityId root = ok(assets::instantiate(world, m, "k.glb", "knight"));
    REQUIRE(world.get<scene::Animator>(root) != nullptr);
    CHECK(world.size() == 4);  // knight, body, hand, sword
    const EntityId hand = world.find_path("/knight/hand").value(), sword = world.find_path("/knight/hand/sword").value();
    CHECK(world.get<scene::Socket>(hand)->joint == "hand");
    near(world.get<scene::Transform>(hand)->position, {0, 2, 0}, 1e-5);
    CHECK(world.get<scene::Transform>(sword)->position == Vec3{0, 0, 1});
    CHECK(world.get<scene::Socket>(sword) == nullptr);
    CHECK(world.get<scene::MeshRenderer>(world.find_path("/knight/body").value())->mesh == "k.glb#mesh/body");

    // Without a skin every node stays, and what moves gets a socket.
    assets::Model chest;
    chest.nodes.push_back({.name = "chest"});
    chest.nodes.push_back({.name = "lid", .parent = 0});
    scene::World plain;
    CHECK(plain.get<scene::Animator>(ok(assets::instantiate(plain, chest, "c.glb", "still"))) == nullptr);
    chest.animations.push_back(bend(1));
    CHECK(plain.get<scene::Animator>(ok(assets::instantiate(plain, chest, "c.glb", "moving"))) != nullptr);
    CHECK(plain.get<scene::Socket>(plain.find_path("/moving/chest").value()) == nullptr);
    CHECK(plain.get<scene::Socket>(plain.find_path("/moving/chest/lid").value())->joint == "lid");
}

TEST_CASE("with a skin, the nodes that show or carry something become entities, and no others") {
    assets::Model m;
    m.meshes.push_back({.name = "body"});
    m.meshes.push_back({.name = "glove"});
    m.lights.push_back({.name = "lamp", .light = scene::PointLight{}});
    m.cameras.push_back({.name = "eye", .camera = {}});
    m.nodes.push_back({.name = "armature", .local = {.position = {0, 1, 0}}});            // 0: empty, above the joints
    m.nodes.push_back({.name = "hips", .parent = 0});                                     // 1: a joint, and no more
    m.nodes.push_back({.name = "chest", .parent = 1, .local = {.position = {0, 1, 0}}, .light = 0});
    m.nodes.push_back({.name = "head", .parent = 2, .local = {.position = {0, 1, 0}}, .camera = 0});
    m.nodes.push_back({.name = "hand", .parent = 2, .local = {.position = {1, 0, 0}}, .mesh = 1});
    m.nodes.push_back({.name = "grip", .parent = 4});                                     // 5: no joint and empty, but it carries the ring
    m.nodes.push_back({.name = "ring", .parent = 5, .mesh = 1});
    m.nodes.push_back({.name = "foot", .parent = 1});                                     // 7: a joint, and no more
    m.nodes.push_back({.name = "nail", .parent = 7});                                     // 8: empty, below a joint
    m.nodes.push_back({.name = "body", .parent = 0, .mesh = 0, .skin = 0});
    m.nodes.push_back({.name = "stand", .mesh = 1});                                      // 10: moves with nothing
    m.skins.push_back({.name = "skin", .joints = {1, 2, 3, 4, 7}, .inverse_bind = std::vector<Mat4>(5)});
    scene::World world;
    ok(assets::instantiate(world, m, "k.glb", "k"));

    struct Expected {
        const char* path;
        bool socket, mesh, light, camera;
    };
    const std::vector<Expected> all{{"/k", false, false, false, false},          {"/k/chest", true, false, true, false}, {"/k/head", true, false, false, true},
                                    {"/k/hand", true, true, false, false},       {"/k/hand/grip", false, false, false, false},
                                    {"/k/hand/grip/ring", false, true, false, false}, {"/k/body", false, true, false, false}, {"/k/stand", false, true, false, false}};
    CHECK(world.size() == all.size());
    for (const Expected& e : all) {
        CAPTURE(std::string(e.path));
        const auto id = world.find_path(e.path);
        REQUIRE(id.has_value());
        CHECK((world.get<scene::Socket>(*id) != nullptr) == e.socket);
        CHECK((world.get<scene::MeshRenderer>(*id) != nullptr) == e.mesh);
        CHECK((world.get<scene::PointLight>(*id) != nullptr) == e.light);
        CHECK((world.get<scene::Camera>(*id) != nullptr) == e.camera);
    }
    // The empty nodes above still count for where things are, and the joints without an entity are in the poses.
    near(world.get<scene::Transform>(world.find_path("/k/head").value())->position, {0, 3, 0}, 1e-6);
    near(world.get<scene::Transform>(world.find_path("/k/hand").value())->position, {1, 2, 0}, 1e-6);
    CHECK(ok(Rig::create(m))->find("foot").has_value());

    // The same without the skin: an entity for every node.
    m.skins.clear();
    m.nodes[9].skin = -1;
    scene::World plain;
    ok(assets::instantiate(plain, m, "k.glb", "k"));
    CHECK(plain.size() == m.nodes.size() + 1);
}

TEST_CASE("node keys are unique and leave unique names alone") {
    assets::Model m;
    for (const char* name : {"a", "", "a", "a_2", "node1"}) m.nodes.push_back({.name = name});
    CHECK(assets::node_keys(m) == std::vector<std::string>{"a", "node1_2", "a_3", "a_2", "node1"});
}

TEST_CASE("matrices come apart and go together again") {
    const Quat q = quat_from_euler(0.4f, -2.1f, 3.0f);
    for (const Vec3 scale : {Vec3{1, 1, 1}, Vec3{2, 0.5f, 3}, Vec3{-1, 2, 1}}) {
        const Mat4 m = compose({1, -2, 3}, q, scale);
        const Parts p = decompose(m);
        const Mat4 again = compose(p.translation, p.rotation, p.scale), unit = m * affine_inverse(m);
        for (std::size_t i = 0; i < 16; ++i) {
            CHECK(std::fabs(again.m[i] - m.m[i]) < 1e-5f);
            CHECK(std::fabs(unit.m[i] - Mat4{}.m[i]) < 1e-5f);
        }
    }
}

TEST_CASE("a clip whose curves come to too many keys is refused") {
    assets::Model m = arm();
    assets::AnimationData clip = bend();
    assets::AnimationChannel& c = clip.channels.front();
    c.interpolation = assets::Interpolation::cubic;
    const std::size_t width = c.values.size() / c.times.size();
    c.times.clear();
    for (int k = 0; k < 5000; ++k) c.times.push_back(static_cast<float>(k) * 20);  // a thousand pieces each
    c.values.assign(c.times.size() * width * 3, 0.0f);
    m.animations.push_back(clip);
    const auto rig = ok(Rig::create(m));
    CHECK(test::errors(Clip::create(*rig, m, 0)).front().code == ErrorCode::limit_exceeded);
}
