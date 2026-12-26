// Figures from the file to what the renderer gets.

#include <cmath>
#include <cstring>
#include <format>

#include "../assets/gltf_builder.h"
#include "aether/animation/player.h"
#include "aether/assets/database.h"
#include "aether/assets/scene.h"
#include "aether/render/asset_source.h"
#include "aether/render/render_scene.h"
#include "aether/scene/serialize.h"
#include "figure_gltf.h"

using namespace aether;
using test::ok;

namespace {

struct Project {
    test::TempDir dir;
    Logger logger;
    JobSystem jobs{2};
    std::unique_ptr<assets::AssetDatabase> db = ok(assets::AssetDatabase::open({.root = dir.path, .cache_dir = {}}, jobs, &logger));
    animation::Library library{[this] { return db.get(); }};
    animation::Player player{library};
    render::AssetSource source{[this] { return db.get(); }};
    render::Extractor extractor{&source};
    scene::World world;
    std::uint64_t version = 1;

    Project() {
        dir.write("figure.glb", test::figure_glb());
        ok(db->import_now("figure.glb"));
        library.refresh(version);
    }
    EntityId place(std::string name) {
        const auto model = db->model(*db->find("figure.glb"));
        return ok(assets::instantiate(world, *model, "figure.glb", std::move(name)));
    }
    void animate(EntityId id, scene::Animator a) { ok(world.set(id, std::move(a))); }
    std::shared_ptr<const render::RenderScene> extract(std::uint64_t tick) { return extractor.extract(world, world.revision(), tick, &player); }
};

void near(Vec3 a, Vec3 b) {
    CAPTURE(a.x); CAPTURE(a.y); CAPTURE(a.z);
    CHECK(std::fabs(a.x - b.x) < 2e-3f);
    CHECK(std::fabs(a.y - b.y) < 2e-3f);
    CHECK(std::fabs(a.z - b.z) < 2e-3f);
}
// Where a vertex of the first part is, in the world.
Vec3 vertex(const render::RenderScene& s, std::size_t figure, std::size_t v, const std::vector<Mat4>& joints) {
    const render::RenderFigure& f = s.figures[figure];
    const render::MeshData& m = s.meshes[f.parts[0].mesh]->data();
    Vec3 out{};
    for (std::size_t i = 0; i < 4; ++i) {
        const Vec3 p = transform_point(joints[f.parts[0].first_joint + m.skin[v].joints[i]], m.positions[v]);
        const float w = static_cast<float>(m.skin[v].weights[i]) / 65535;
        out = {out.x + p.x * w, out.y + p.y * w, out.z + p.z * w};
    }
    return transform_point(f.transform, out);
}
// Of the vertex at the top of the body with x = 0.1, whatever order the importer gave them.
std::size_t top(const render::RenderScene& s) {
    const auto& p = s.meshes[s.figures[0].parts[0].mesh]->data().positions;
    for (std::size_t v = 0; v < p.size(); ++v)
        if (p[v].y == 2 && p[v].x > 0) return v;
    FAIL("no such vertex");
    return 0;
}
const render::RenderInstance& instance(const render::RenderScene& s, EntityId id) {
    const auto it = std::ranges::find(s.instances, id, &render::RenderInstance::entity);
    REQUIRE(it != s.instances.end());
    return *it;
}

constexpr float h = 0.70710678f;

}  // namespace

TEST_CASE("a figure keeps the pose of its file until a clip is named, and then shows it at its time") {
    Project p;
    const EntityId figure = p.place("one");
    ok(p.world.set(figure, scene::Transform{.position = {10, 0, 0}}));
    const EntityId sword = p.world.find_path("/one/hand/sword").value();
    auto s = p.extract(0);
    REQUIRE(s->figures.size() == 1);
    CHECK(s->figures[0].entity == figure);
    REQUIRE(s->figures[0].parts.size() == 1);
    CHECK(s->figures[0].joints.size() == 2);
    CHECK(s->instances.size() == 2);
    near(vertex(*s, 0, top(*s), s->figures[0].joints), {10.1f, 2, 0});
    near(transform_point(instance(*s, sword).transform, {0, 0, 0}), {10, 2, 0});
    CHECK(instance(*s, sword).figure == render::kNoFigure);

    p.animate(figure, {.clip = "figure.glb#animation/Lean", .time = 0.5f});
    s = p.extract(0);
    CHECK(s->issue_count == 0);
    // Turned by 45 degrees around the ground, with what hangs on the hand.
    near(vertex(*s, 0, top(*s), s->figures[0].joints), {10 + (0.1f - 2) * h, (0.1f + 2) * h, 0});
    near(transform_point(instance(*s, sword).transform, {0, 0, 0}), {10 - 2 * h, 2 * h, 0});
    const render::RenderInstance& body = instance(*s, s->figures[0].parts[0].entity);
    CHECK(body.figure == 0);
    CHECK(body.bounds.min.x < 10 - 2 * h);  // the box follows the pose
    CHECK(body.bounds.max.y < 2);
    CHECK(body.bounds.min.x > 10 - 2 * h - 0.4f);
}

TEST_CASE("figures share meshes and have their own poses, with where they were a tick before") {
    Project p;
    const EntityId a = p.place("a"), b = p.place("b");
    p.animate(a, {.clip = "figure.glb#animation/Rise"});
    p.animate(b, {.clip = "figure.glb#animation/Rise", .speed = 0, .time = 0.25f});
    p.player.advance(p.world, 0.25);
    const auto first = p.extract(1);
    REQUIRE(first->figures.size() == 2);
    CHECK(first->figures[0].parts[0].mesh == first->figures[1].parts[0].mesh);
    CHECK(first->figures[0].pose != first->figures[1].pose);
    CHECK(first->figures[0].previous_joints == first->figures[0].joints);  // it was not there before
    p.player.advance(p.world, 0.25);
    const auto second = p.extract(2);
    const std::size_t v = top(*second);
    near(vertex(*second, 0, v, second->figures[0].joints), {0.1f, 2.5f, 0});
    near(vertex(*second, 0, v, second->figures[0].previous_joints), {0.1f, 2.25f, 0});
    CHECK(second->figures[1].pose == first->figures[1].pose);  // that one stands still
    CHECK(second->figures[1].previous_joints == second->figures[1].joints);
    CHECK(second->changes.size() == 2);  // a's body, and its sword

    // The same tick again shows the same, with the same motion.
    const auto again = p.extract(2);
    CHECK(again->figures[0].pose == second->figures[0].pose);
    CHECK(again->figures[0].previous_joints == second->figures[0].previous_joints);

    // Between the ticks it is on its way, as another pose.
    const auto half = render::between(second, 0.5f);
    near(vertex(*half, 0, v, half->figures[0].joints), {0.1f, 2.375f, 0});
    CHECK(half->figures[0].pose != second->figures[0].pose);
    CHECK(half->figures[1].pose == second->figures[1].pose);
}

TEST_CASE("what is hidden stays a part of its figure") {
    Project p;
    const EntityId figure = p.place("one");
    const auto shown = p.extract(0);
    const EntityId body = shown->figures[0].parts[0].entity;
    scene::MeshRenderer m = *p.world.get<scene::MeshRenderer>(body);
    m.visible = false;
    ok(p.world.set(body, m));
    const auto hidden = p.extract(0);
    REQUIRE(hidden->figures.size() == 1);
    CHECK_FALSE(hidden->figures[0].parts[0].visible);
    CHECK(hidden->figures[0].pose != shown->figures[0].pose);
    CHECK(hidden->instances.size() == 1);  // the sword
    // Without an Animator there is no figure: the mesh as it came.
    ok(p.world.remove(figure, scene::ComponentType::animator));
    m.visible = true;
    ok(p.world.set(body, m));
    const auto plain = p.extract(0);
    CHECK(plain->figures.empty());
    CHECK(instance(*plain, body).figure == render::kNoFigure);
}

TEST_CASE("another clip goes over from what is shown, and nothing that is only looked at changes that") {
    Project p;
    const EntityId figure = p.place("one");
    p.animate(figure, {.clip = "figure.glb#animation/Rise", .speed = 0, .loop = false, .time = 1});
    p.player.advance(p.world, 0.1);
    p.animate(figure, {.clip = "figure.glb#animation/Lean", .speed = 0, .time = 0, .blend_time = 0.4f});
    (void)p.extract(1);
    CHECK(p.player.playing(p.world, figure).size() == 1);  // only a tick takes the change
    std::vector<float> heights;
    for (std::uint64_t tick = 2; tick < 8; ++tick) {
        p.player.advance(p.world, 0.1);
        const auto s = p.extract(tick);
        heights.push_back(vertex(*s, 0, top(*s), s->figures[0].joints).y);
    }
    const std::vector<float> expected{2.75f, 2.5f, 2.25f, 2, 2, 2};
    for (std::size_t i = 0; i < expected.size(); ++i) CHECK(heights[i] == doctest::Approx(expected[i]).epsilon(1e-3));
    CHECK(p.player.playing(p.world, figure).size() == 1);
}

TEST_CASE("another restart plays the clip again from its time, within the blend time; the number itself means nothing") {
    Project p;
    const EntityId figure = p.place("one");
    scene::Animator rise{.clip = "figure.glb#animation/Rise", .loop = false, .blend_time = 0.4f, .restart = 7};
    p.animate(figure, rise);
    p.player.advance(p.world, 0.5);
    CHECK(p.player.playing(p.world, figure).size() == 1);  // that it is not 0 starts nothing
    p.player.advance(p.world, 0.5);
    REQUIRE(p.player.playing(p.world, figure).back().seconds == doctest::Approx(1));

    rise.restart = 3;  // also downwards
    p.animate(figure, rise);
    p.player.advance(p.world, 0.1);
    const auto both = p.player.playing(p.world, figure);
    REQUIRE(both.size() == 2);
    CHECK(both[0].seconds == doctest::Approx(1));
    CHECK(both[1].seconds == doctest::Approx(0.1));
    CHECK(both[1].weight() == doctest::Approx(0.25));

    p.animate(figure, rise);  // the same again is no change
    for (int i = 0; i < 3; ++i) p.player.advance(p.world, 0.1);
    REQUIRE(p.player.playing(p.world, figure).size() == 1);
    CHECK(p.player.playing(p.world, figure)[0].seconds == doctest::Approx(0.4));

    // Loaded anew with the number that it had, it is where a scene that never counted is.
    p.player.forget();
    p.player.advance(p.world, 0.1);
    REQUIRE(p.player.playing(p.world, figure).size() == 1);
    CHECK(p.player.playing(p.world, figure)[0].seconds == doctest::Approx(0.1));
}

TEST_CASE("problems are told once, with what there is instead") {
    Project p;
    const EntityId figure = p.place("one");
    p.animate(figure, {.clip = "figure.glb#animation/Leap"});
    const EntityId stray = ok(p.world.create({scene::Transform{}, scene::Socket{.joint = "hand"}}));
    const EntityId wrong = ok(p.world.create({scene::Transform{}, scene::Socket{.joint = "tail"}}, figure));
    const auto s = p.extract(0);
    const auto said = [&](EntityId id) {
        std::string all;
        for (const auto& i : s->issues)
            if (i.entity == id) all += i.message;
        return all;
    };
    CHECK(said(figure).contains("Lean, Rise"));
    CHECK(said(stray).contains("no Animator above"));
    CHECK(said(wrong).contains("arm"));
}

TEST_CASE("a scene from before figures, with an entity for every joint, loads and shows what it did; an Animator makes it move") {
    Project p;
    const std::string mesh = "figure.glb#mesh/";
    const EntityId root = ok(p.world.create({scene::Name{"old"}, scene::Transform{.position = {3, 0, 0}}}));
    const auto node = [&](const char* name, EntityId parent, Vec3 at) { return ok(p.world.create({scene::Name{name}, scene::Transform{.position = at}}, parent)); };
    const EntityId rig = node("rig", root, {}), arm = node("arm", rig, {}), hand = node("hand", arm, {0, 1, 0});
    const EntityId body = node("body", rig, {}), sword = node("sword", hand, {0, 1, 0});
    ok(p.world.set(body, scene::MeshRenderer{.mesh = mesh + "body"}));
    ok(p.world.set(sword, scene::MeshRenderer{.mesh = mesh + "sword"}));
    p.world = ok(scene::load_scene(ok(scene::save_scene(p.world))));
    REQUIRE(p.world.find_path("/old/rig/arm/hand/sword") == sword);

    const auto still = p.extract(0);
    CHECK(still->issue_count == 0);
    CHECK(still->figures.empty());
    CHECK(still->instances.size() == 2);
    near(transform_point(instance(*still, sword).transform, {0, 0, 0}), {3, 2, 0});

    p.animate(root, {.clip = "figure.glb#animation/Lean", .time = 0.5f});
    const auto moving = p.extract(0);
    CHECK(moving->issue_count == 0);
    REQUIRE(moving->figures.size() == 1);
    near(vertex(*moving, 0, top(*moving), moving->figures[0].joints), {3 + (0.1f - 2) * h, (0.1f + 2) * h, 0});
    near(transform_point(instance(*moving, sword).transform, {0, 0, 0}), {3, 2, 0});  // it has no Socket
}

namespace {

// The walker, walking, with a player of its own to move it on.
struct Walking : Project {
    EntityId id{};
    scene::Animator a{.clip = "walker.glb#animation/Walk", .events = Json::make_array()};
    Walking() {
        dir.write("walker.glb", test::walker_glb());
        ok(db->import_now("walker.glb"));
        library.refresh(++version);
        id = ok(assets::instantiate(world, *db->model(*db->find("walker.glb")), "walker.glb", "w"));
    }
    void layers(std::string_view text) { a.layers = ok(parse_json(text)); }
    void step(double dt) {
        animate(id, a);
        player.advance(world, dt);
        player.look(world);
    }
    Vec3 joint(std::string_view name) const {
        const animation::Figure* f = player.find(id);
        REQUIRE(f != nullptr);
        REQUIRE(f->poses.size() == 1);
        const auto j = f->poses[0].rig->find(name);
        REQUIRE(j);
        const Mat4& m = f->poses[0].joints[*j];
        return {m.m[12], m.m[13], m.m[14]};
    }
};

constexpr const char* kStrike = R"([{"clip":"walker.glb#animation/Attack","from":"spine","loop":false}])";

}  // namespace

TEST_CASE("a layer moves the joint it names and what is below it, and leaves the rest to the clip") {
    Walking w;
    w.layers(kStrike);
    w.step(0.5);
    near(w.joint("leg"), {0.7f, 0.5f, 0});   // walks
    near(w.joint("spine"), {0, 1.5f, 0});    // strikes
    near(w.joint("arm"), {0.3f, 2.5f, 0});
    // Half as much of it, and then from the arm on only.
    w.layers(R"([{"clip":"walker.glb#animation/Attack","from":"spine","loop":false,"weight":0.5}])");
    w.step(0);
    near(w.joint("spine"), {0, 1.5f, 0.05f});
    w.layers(R"([{"clip":"walker.glb#animation/Attack","from":"arm","loop":false}])");
    w.step(0);
    near(w.joint("spine"), {0, 1.5f, 0.1f});
    near(w.joint("arm"), {0.3f, 2.5f, 0.1f});
    CHECK(w.player.problems().empty());
    // A later slot covers an earlier one.
    w.layers(R"([{"clip":"walker.glb#animation/Attack"},{},{"clip":"walker.glb#animation/Walk","from":"leg","blend_in":0}])");
    w.step(0);
    near(w.joint("arm"), {0.3f, 2.5f, 0});
    CHECK(w.joint("leg").x < 2);
    // A joint that is not there moves nothing, and is said.
    w.layers(R"([{"clip":"walker.glb#animation/Attack","from":"neck"}])");
    w.step(0);
    near(w.joint("arm"), {0.3f, 2.0f, 0.1f});
    REQUIRE(w.player.problems().size() == 1);
    CHECK(w.player.problems()[0].message.contains("no joint 'neck'"));
}

TEST_CASE("an additive layer adds what its clip does beyond the pose it names") {
    Walking w;
    const auto with = [&](std::string_view reference_time, std::string_view weight) {
        w.layers(std::format(R"([{{"clip":"walker.glb#animation/Breathe","additive":true,"weight":{},"reference":{{"clip":"walker.glb#animation/Breathe","time":{}}}}}])",
                             weight, reference_time));
    };
    with("0", "1");
    w.step(0.5);
    near(w.joint("spine"), {0, 1.6f, 0.1f});   // walking's lean stays; 0.1 more than at Breathe's start
    near(w.joint("leg"), {0.7f, 0.5f, 0});     // Breathe does not move it, beyond its own reference or any other
    near(w.joint("arm"), {0.3f, 2.1f, 0.1f});
    with("0", "0.5");
    w.step(0);
    near(w.joint("spine"), {0, 1.55f, 0.1f});
    with("1", "1");
    w.step(0);
    near(w.joint("spine"), {0, 1.4f, 0.1f});
}

TEST_CASE("a layer fades in, fades out at its end, plays again, and stops") {
    Walking w;
    w.step(0);
    w.layers(kStrike);
    const auto arm = [&](double dt) {
        w.step(dt);
        return w.joint("arm").y;
    };
    const auto at = [](float y) { return doctest::Approx(y).epsilon(0.001); };
    CHECK(arm(0.1) == at(2.05f));   // half in, 0.1 into the strike
    CHECK(arm(0.4) == at(2.5f));    // all of it
    CHECK(arm(0.4) == at(2.45f));   // 0.1 before the end: half out
    CHECK(arm(0.2) == at(2.0f));    // over: nothing of it
    near(w.joint("spine"), {0, 1.5f, 0.1f});
    CHECK(w.player.slots(w.world, w.id)[0].size() == 1);  // still there, to be asked about

    w.a.layers = ok(parse_json(R"([{"clip":"walker.glb#animation/Attack","from":"spine","loop":false,"restart":1}])"));
    CHECK(arm(0.1) == at(2.05f));   // again, faded in anew
    CHECK(arm(0.4) == at(2.5f));
    w.a.layers = ok(parse_json(R"([{"clip":"walker.glb#animation/Attack","from":"spine","loop":false,"restart":2}])"));
    CHECK(arm(0.1) == at(2.35f));   // half the new one at 0.1, half the old one at 0.6
    CHECK(arm(0.4) == at(2.5f));

    w.a.layers = ok(parse_json(R"([{"clip":""}])"));
    CHECK(arm(0.1) == at(2.3f));    // half of the strike at 0.6 is left, with the blend_out it had
    CHECK(arm(0.1) == at(2.0f));
    CHECK(w.player.slots(w.world, w.id)[0].empty());
}

TEST_CASE("events of a layer's clip are heard once each time playback passes them") {
    Walking w;
    w.a.events = ok(parse_json(R"([{"clip":"Attack","time":0.6,"name":"hit"},{"clip":"Walk","time":0.3,"name":"step"}])"));
    w.step(0);
    w.layers(kStrike);
    std::string heard;
    const auto run = [&](int ticks) {
        heard.clear();
        for (int i = 0; i < ticks; ++i) {
            w.step(0.1);
            for (const auto& f : w.player.fired()) heard += f.name + " ";
        }
        return heard;
    };
    CHECK(run(20) == "step hit step ");  // the walk loops; the strike was once
    w.a.layers = ok(parse_json(R"([{"clip":"walker.glb#animation/Attack","restart":1}])"));
    CHECK(run(20) == "step hit step hit ");  // looping now, a hit every round
    w.a.layers = ok(parse_json(R"([{"clip":"walker.glb#animation/Walk","blend_in":2}])"));
    CHECK(run(10) == "step step ");  // the clip being left is silent: the two are Walk's and the layer's
}

TEST_CASE("slots that hold nothing, or cover nothing, leave the pose to the last bit") {
    Walking plain, layered;
    layered.layers(R"([{},{"clip":""},{"clip":"walker.glb#animation/Attack","weight":0},{"clip":"walker.glb#animation/Attack","from":"neck"}])");
    for (int i = 0; i < 90; ++i) {
        plain.step(1.0 / 60);
        layered.step(1.0 / 60);
        const auto& a = plain.player.find(plain.id)->poses.at(0).joints;
        const auto& b = layered.player.find(layered.id)->poses.at(0).joints;
        REQUIRE(a.size() == b.size());
        REQUIRE(std::memcmp(a.data(), b.data(), a.size() * sizeof(Mat4)) == 0);
    }
}
