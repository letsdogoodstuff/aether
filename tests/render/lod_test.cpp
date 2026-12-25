// Levels of detail (Settings::geometry_error_pixels): a mesh is shown with the coarsest of its levels whose error stays
// under the limit on the output, the same for the picture and for rays, and nobody sees it happen.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <set>
#include <tuple>

#include "gpu.h"
#include "levels.h"
#include "testing.h"

using namespace test;

namespace {
constexpr std::uint32_t kAround = 128, kDown = 64;
constexpr float kPi = 3.14159265358979f;

// A ball a metre across whose levels take every 2nd, 4th and 8th ring and segment.
std::shared_ptr<const render::Mesh> ball(std::uint32_t around = kAround, std::uint32_t down = kDown) {
    render::MeshData d;
    for (std::uint32_t r = 0; r <= down; ++r)
        for (std::uint32_t s = 0; s <= around; ++s) {
            const float a = kPi * static_cast<float>(r) / static_cast<float>(down), b = 2 * kPi * static_cast<float>(s % around) / static_cast<float>(around);
            const Vec3 n{std::sin(a) * std::cos(b), std::cos(a), -std::sin(a) * std::sin(b)};
            d.positions.push_back({n.x * 0.5f, n.y * 0.5f, n.z * 0.5f});
            d.normals.push_back(n);
        }
    const auto triangles = [&](std::uint32_t step) {
        std::vector<std::uint32_t> out;
        for (std::uint32_t r = 0; r < down; r += step)
            for (std::uint32_t s = 0; s < around; s += step) {
                const std::uint32_t a = r * (around + 1) + s, b = a + step, c = a + step * (around + 1), e = c + step;
                if (r != 0) out.insert(out.end(), {a, c, b});
                if (r + step != down) out.insert(out.end(), {b, c, e});
            }
        return out;
    };
    d.indices = triangles(1);
    for (const std::uint32_t step : {2u, 4u, 8u}) {
        auto indices = triangles(step);
        const auto count = static_cast<std::uint32_t>(indices.size());
        d.levels.push_back({.indices = std::move(indices), .parts = {{0, count}}, .error = 0.5f * (1 - std::cos(kPi * static_cast<float>(step) / static_cast<float>(around)))});
    }
    return ok(render::Mesh::create("ball", std::move(d)));
}

// A floor and balls on it, the first of polished metal, which shows the others.
struct Balls {
    Stage s;
    std::vector<EntityId> ids;
    std::shared_ptr<const render::Mesh> mesh = ball();
    Balls() {
        s.add({{"SkyLight", R"({"intensity":1})"}});
        s.add({{"DirectionalLight", R"({"lux":10000})"}, {"Transform", R"({"rotation":{"deg":[-50,35,0]}})"}});
        s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,-0.5,0],"scale":[40,1,40]})"}, {"Material", R"({"base_color":[0.5,0.5,0.5],"roughness":0.8})"}});
        for (int i = 0; i < 5; ++i)
            ids.push_back(s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", std::format(R"({{"position":[{},0.5,{}]}})", 1.3 * (i - 2), i % 2 == 0 ? 0.0 : -1.2)},
                                 {"Material", i == 2 ? R"({"base_color":[0.9,0.9,0.9],"metallic":1,"roughness":0.05})" : R"({"base_color":[0.7,0.3,0.2],"roughness":0.5})"}}));
    }
    std::shared_ptr<const render::RenderScene> extract() {
        auto scene = std::make_shared<render::RenderScene>(*s.extract());
        const auto number = static_cast<std::uint32_t>(scene->meshes.size());
        scene->meshes.push_back(mesh);
        for (render::RenderInstance& i : scene->instances)
            if (std::ranges::contains(ids, i.entity)) i.mesh = number;
        std::ranges::stable_sort(scene->instances, {}, [](const render::RenderInstance& i) { return std::tuple(i.mesh, i.part, i.entity); });
        return scene;
    }
};

std::uint32_t triangles_of(const render::RenderScene& s, EntityId id) {
    for (const render::RenderInstance& i : s.instances)
        if (i.entity == id) return static_cast<std::uint32_t>(s.meshes[i.mesh]->data().indices.size() / 3);
    return 0;
}
render::LevelView from(Vec3 at) { return render::level_view(look(at, {0, 0.5f, 0}, 40), 270); }
double difference(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b) {
    double sum = 0;
    for (std::size_t i = 0; i < a.size(); ++i) sum += std::abs(int{a[i]} - int{b[i]});
    return sum / static_cast<double>(a.size()) * 4 / 3;
}
}  // namespace

TEST_CASE("the coarsest level within the limit is taken, and the finer of two cameras' wishes") {
    Balls b;
    const auto scene = b.extract();
    render::Levels levels;
    const std::uint32_t full = triangles_of(*scene, b.ids[0]);
    const std::array near{from({0, 1, 1.0f})};
    const std::array far{from({0, 4, 30})};
    const std::array both{far[0], near[0]};
    const auto close = levels.choose(scene, near, 1, false), distant = levels.choose(scene, far, 1, false), two = levels.choose(scene, both, 1, false);
    CHECK(triangles_of(*distant, b.ids[0]) < full / 30);
    for (const EntityId id : b.ids) CHECK(triangles_of(*two, id) == triangles_of(*close, id));
    CHECK(triangles_of(*close, b.ids[2]) > triangles_of(*distant, b.ids[2]));
    CHECK(levels.choose(scene, far, 0, false) == scene);  // every triangle
    CHECK(levels.choose(scene, far, 1, false) != scene);
    CHECK(levels.choose(scene, far, 1, false) == levels.choose(scene, far, 1, false));
    // A level holds only the vertices that it uses.
    const auto at = std::ranges::find(distant->instances, b.ids[0], &render::RenderInstance::entity);
    REQUIRE(at != distant->instances.end());
    CHECK(distant->meshes[at->mesh]->data().positions.size() < b.mesh->data().positions.size() / 30);
}

TEST_CASE("live, a mesh gets coarser only once it is well within the limit") {
    Balls b;
    const auto scene = b.extract();
    const EntityId id = b.ids[2];  // at the middle
    const float error = b.mesh->data().levels[0].error, focal = from({0, 0, 1}).focal;
    const auto view = [&](float pixels) {  // from where level 1 is off by this many pixels of the ball at the middle
        render::LevelView v = from({0, 0, 1});
        v.eye = {0, 0.5f, error * focal / pixels + 0.5f};
        return std::array{v};
    };
    const auto shows = [&](render::Levels& levels, float pixels) { return triangles_of(*levels.choose(scene, view(pixels), 1, true), id); };
    const std::uint32_t full = triangles_of(*scene, id);
    render::Levels levels;
    CHECK(shows(levels, 1.1f) == full);
    CHECK(shows(levels, 0.9f) == full);  // within the limit, but not well
    CHECK(shows(levels, 0.7f) < full);
    CHECK(shows(levels, 0.9f) < full);  // and it stays
    CHECK(shows(levels, 1.1f) == full);
}

TEST_CASE("live, a mesh is shown once the GPU has it; finer levels share a picture as far as its work goes") {
    Balls b;
    auto scene = std::make_shared<render::RenderScene>(*b.extract());
    // Forty balls, each a mesh of its own: 650,000 triangles in full.
    const render::RenderInstance one = *std::ranges::find(scene->instances, b.ids[2], &render::RenderInstance::entity);
    scene->instances.clear();
    scene->meshes.clear();
    for (std::uint32_t i = 0; i < 40; ++i) {
        render::RenderInstance next = one;
        next.entity = {one.entity.value + 100 + i};
        next.mesh = i;
        scene->meshes.push_back(ball());
        scene->instances.push_back(next);
    }
    const std::array far{from({0, 0.5f, 60})};
    const std::array near{from({0, 0.5f, 0.6f})};
    const std::uint64_t full = scene->meshes[0]->data().indices.size() / 3;
    const auto in_full = [&](const render::RenderScene& s) { return std::ranges::count_if(s.instances, [&](const render::RenderInstance& i) { return s.meshes[i.mesh]->data().indices.size() / 3 == full; }); };
    std::set<std::uint64_t> there;  // as if the GPU had these
    const auto picture = [&](render::Levels& levels, const std::array<render::LevelView, 1>& view, render::Staging& staging) {
        staging = {.ready = [&](const render::Mesh& m) { return there.contains(m.id()); }};
        const auto out = levels.choose(scene, view, 1, true, &staging);
        for (const auto& m : staging.ahead) there.insert(m->id());
        return out;
    };
    // New things that are small come at once, and the rest when they are there; what is not there yet is left out.
    render::Levels fresh;
    render::Staging staging;
    const auto first = picture(fresh, near, staging);
    CHECK(first->instances.size() == render::Levels::kAtOnce / full);
    CHECK(staging.ahead.size() == 40 - first->instances.size());
    CHECK(staging.waiting);
    CHECK(picture(fresh, near, staging)->instances.size() == 40);
    // Coming closer: the coarse ones stay until the finer ones are there, a share of them each picture.
    render::Levels levels;
    there.clear();
    CHECK(in_full(*levels.choose(scene, far, 1, true)) == 0);
    int pictures = 0;
    std::ptrdiff_t before = 0;
    for (; before < 40 && pictures < 60; ++pictures) {
        const auto out = picture(levels, near, staging);
        CHECK(out->instances.size() == 40);
        CHECK(staging.ahead.size() * full <= render::Levels::kFinerTriangles);
        CHECK(in_full(*out) - before <= static_cast<std::ptrdiff_t>(render::Levels::kFinerTriangles / full));
        before = in_full(*out);
    }
    CHECK(before == 40);
    MESSAGE("forty balls of ", full, " triangles are all sharp after ", pictures, " pictures");
    // Six of these balls fit in kFinerTriangles: seven pictures ask for the forty, and one more shows the last of them.
    CHECK(pictures <= 8);
}

TEST_CASE("live, three hundred props that the camera jumps to are sharp within half a second") {
    Balls b;
    auto scene = std::make_shared<render::RenderScene>(*b.extract());
    const render::RenderInstance one = *std::ranges::find(scene->instances, b.ids[2], &render::RenderInstance::entity);
    scene->instances.clear();
    scene->meshes.clear();
    for (std::uint32_t i = 0; i < 300; ++i) {  // of 8,000 triangles each
        render::RenderInstance next = one;
        next.entity = {one.entity.value + 100 + i};
        next.mesh = i;
        scene->meshes.push_back(ball(64, 64));
        scene->instances.push_back(next);
    }
    const std::array far{from({0, 0.5f, 60})};
    const std::array near{from({0, 0.5f, 1.2f})};
    std::set<std::uint64_t> there;
    render::Levels levels;
    static_cast<void>(levels.choose(scene, far, 1, true));
    const auto wanted = render::Levels().choose(scene, near, 1, false);
    std::uint64_t all = 0;
    for (const render::RenderInstance& i : wanted->instances) all += wanted->meshes[i.mesh]->data().indices.size();
    int pictures = 0;
    for (std::uint64_t shown = 0; shown < all && pictures < 120; ++pictures) {
        render::Staging staging{.ready = [&](const render::Mesh& m) { return there.contains(m.id()); }};
        const auto out = levels.choose(scene, near, 1, true, &staging);
        for (const auto& m : staging.ahead) there.insert(m->id());
        CHECK(out->instances.size() == 300);
        shown = 0;
        for (const render::RenderInstance& i : out->instances) shown += out->meshes[i.mesh]->data().indices.size();
    }
    MESSAGE("sharp ", pictures, " pictures after the jump, ", all / 3, " triangles");
    // kFinerMeshes, ten, a picture: thirty ask for the three hundred, one more shows the last, and a few to spare.
    CHECK(pictures <= 35);
    // Away again: what only saves work changes a few meshes at a time too, and nothing is missing meanwhile.
    render::Staging back{.ready = [&](const render::Mesh& m) { return there.contains(m.id()); }};
    const auto out = levels.choose(scene, far, 1, true, &back);
    CHECK(back.ahead.size() <= render::Levels::kFinerMeshes);
    CHECK(out->instances.size() == 300);
}

TEST_CASE("live, a large new thing arrives whole, and then the picture is the capture's") {
    Balls b;
    const auto without = b.extract();
    // A ball of 260,000 triangles, which needs larger buffers and several pictures.
    render::MeshData d;
    for (std::uint32_t r = 0; r <= 256; ++r)
        for (std::uint32_t s = 0; s <= 512; ++s) {
            const float a = kPi * static_cast<float>(r) / 256, c = 2 * kPi * static_cast<float>(s % 512) / 512;
            const Vec3 n{std::sin(a) * std::cos(c), std::cos(a), -std::sin(a) * std::sin(c)};
            d.positions.push_back({n.x * 0.8f, n.y * 0.8f, n.z * 0.8f});
            d.normals.push_back(n);
        }
    for (std::uint32_t r = 0; r < 256; ++r)
        for (std::uint32_t s = 0; s < 512; ++s) {
            const std::uint32_t a = r * 513 + s, e = a + 513;
            if (r != 0) d.indices.insert(d.indices.end(), {a, e, a + 1});
            if (r != 255) d.indices.insert(d.indices.end(), {a + 1, e, e + 1});
        }
    auto with = std::make_shared<render::RenderScene>(*without);
    with->meshes.push_back(ok(render::Mesh::create("large", std::move(d))));
    render::RenderInstance big = with->instances.back();
    big.entity = {big.entity.value + 100};
    big.mesh = static_cast<std::uint32_t>(with->meshes.size() - 1);
    big.transform.m[12] = 0, big.transform.m[13] = 1.8f, big.transform.m[14] = 0;
    big.previous_transform = big.transform;
    big.bounds = {{-0.8f, 1.0f, -0.8f}, {0.8f, 2.6f, 0.8f}};
    with->instances.push_back(big);
    const auto camera = look({0, 3, 9}, {0, 0.5f, 0}, 40);
    for (const auto mode : {render::Mode::fast, render::Mode::radiance}) {
        std::vector<std::vector<std::uint8_t>> shown;
        int settled_at = 0;
        for (int i = 0; i < 400 && settled_at == 0; ++i) {
            render::LiveRequest q{.scene = i < 8 ? without : with, .camera = camera, .width = 480, .height = 270, .ev100 = 14.0f, .cut = i == 0, .read_back = true};
            q.settings.mode = mode;
            const render::LiveResult r = ok(renderer().live(q));
            for (const auto& p : r.pictures) {
                std::vector<std::uint8_t> tight(std::size_t{p.width} * p.height * 4);
                for (std::size_t y = 0; y < p.height; ++y) std::memcpy(&tight[y * p.width * 4], p.rgba.data() + y * p.pitch, std::size_t{p.width} * 4);
                shown.push_back(std::move(tight));
            }
            if (i > 40 && r.settled) settled_at = i;
        }
        ok(renderer().finish_live());
        CHECK(settled_at != 0);
        const auto exact = draw(with, camera, {Buffer::final}, [&](auto& q) { q.settings.mode = mode; q.width = 480; q.height = 270; q.frames = 64; q.ev100 = 14.0f; });
        const double apart = difference(shown.back(), exact.images[0].bytes);
        MESSAGE(render::to_string(mode), ": settled after ", settled_at - 8, " pictures, ", apart, " of 255 from a capture");
        CHECK(apart < 1.5);
    }
}

TEST_CASE("with levels a picture looks as with every triangle") {
    Balls b;
    const auto scene = b.extract();
    const auto camera = look({0, 3, 9}, {0, 0.5f, 0}, 40);
    for (const auto mode : {render::Mode::fast, render::Mode::radiance}) {
        const auto take = [&](float pixels) {
            return draw(scene, camera, {Buffer::final}, [&](auto& q) { q.settings.mode = mode; q.settings.geometry_error_pixels = pixels; q.width = 480; q.height = 270; q.frames = 64; q.ev100 = 14.0f; });
        };
        const auto full = take(0), coarse = take(1);
        const double apart = difference(full.images[0].bytes, coarse.images[0].bytes), noise = difference(full.images[0].bytes, take(0).images[0].bytes);
        MESSAGE(render::to_string(mode), ": ", full.triangles_drawn, " triangles against ", coarse.triangles_drawn, "; pictures apart by ", apart, " of 255, twice the full one by ", noise);
        CHECK(coarse.triangles_drawn < full.triangles_drawn / 4);
        CHECK(apart < 0.35);
        save(full.images[0], std::string("lod_full_") + std::string(render::to_string(mode)));
        save(coarse.images[0], std::string("lod_coarse_") + std::string(render::to_string(mode)));
    }
}

TEST_CASE("right after a switch the light is as it is a while later") {
    Balls b;
    const auto scene = b.extract();
    const auto camera = look({0, 3, 9}, {0, 0.5f, 0}, 40);
    std::vector<std::vector<std::uint8_t>> shown;
    for (int i = 0; i < 120; ++i) {
        render::LiveRequest q{.scene = scene, .camera = camera, .width = 480, .height = 270, .ev100 = 14.0f, .cut = i == 0, .read_back = true};
        q.settings.mode = render::Mode::radiance;
        q.settings.geometry_error_pixels = i < 80 ? 0.0f : 1.0f;
        const render::LiveResult r = ok(renderer().live(q));
        for (const auto& p : r.pictures) {
            std::vector<std::uint8_t> tight(std::size_t{p.width} * p.height * 4);
            for (std::size_t y = 0; y < p.height; ++y) std::memcpy(&tight[y * p.width * 4], p.rgba.data() + y * p.pitch, std::size_t{p.width} * 4);
            shown.push_back(std::move(tight));
        }
    }
    ok(renderer().finish_live());
    REQUIRE(shown.size() > 110);
    // Pictures 80 to 83 are the first with levels; 110 is long after.
    const double settled = difference(shown[79], shown[78]);
    double step = 0, later = 0;
    for (int i = 80; i < 86; ++i) step = std::max(step, difference(shown[static_cast<std::size_t>(i)], shown[static_cast<std::size_t>(i - 1)])), later = std::max(later, difference(shown[static_cast<std::size_t>(i)], shown[110]));
    MESSAGE("from picture to picture before the switch ", settled, ", at most at the switch ", step, "; apart from long after ", later);
    CHECK(step < settled + 0.3);
    CHECK(later < difference(shown[79], shown[110]) + 0.3);
}

TEST_CASE("live, another world has everything and its exposure in its first picture") {
    Balls b;
    const auto before = b.extract();
    // The same with a lamp less, far fewer lux and a ball that is too large to come at once into a running world.
    auto next = std::make_shared<render::RenderScene>(*before);
    next->world = render::new_world();
    next->meshes.push_back(ball(512, 256));
    render::RenderInstance big = next->instances.back();
    big.entity = {big.entity.value + 100};
    big.mesh = static_cast<std::uint32_t>(next->meshes.size() - 1);
    big.transform.m[12] = 0, big.transform.m[13] = 1.8f, big.transform.m[14] = 0;
    big.previous_transform = big.transform;
    big.bounds = {{-0.5f, 1.3f, -0.5f}, {0.5f, 2.3f, 0.5f}};
    next->instances.push_back(big);
    next->lights.front().intensity *= 0.1f;
    const auto picture = [&](const std::shared_ptr<const render::RenderScene>& scene, bool cut) {
        render::LiveRequest q{.scene = scene, .camera = look({0, 3, 9}, {0, 0.5f, 0}, 40), .width = 480, .height = 270, .cut = cut, .read_back = true};
        q.settings.geometry_error_pixels = 0;
        render::LiveResult r = ok(renderer().live(q));
        render::LiveResult rest = ok(renderer().finish_live());
        for (auto& p : rest.pictures) r.pictures.push_back(std::move(p));
        REQUIRE(r.pictures.size() == 1);
        std::vector<std::uint8_t> tight(std::size_t{r.pictures[0].width} * r.pictures[0].height * 4);
        for (std::size_t y = 0; y < r.pictures[0].height; ++y) std::memcpy(&tight[y * r.pictures[0].width * 4], r.pictures[0].rgba.data() + y * r.pictures[0].pitch, std::size_t{r.pictures[0].width} * 4);
        return std::pair{tight, r.ev100};
    };
    const auto fresh = picture(next, true);
    const auto old = picture(before, true);
    for (int i = 0; i < 4; ++i) static_cast<void>(picture(before, false));
    const auto after = picture(next, false);
    MESSAGE("EV100 ", old.second, " before, ", after.second, " in the first picture after, ", fresh.second, " of a fresh start; apart from it by ", difference(after.first, fresh.first), " of 255");
    CHECK(std::fabs(after.second - fresh.second) < 0.1f);
    CHECK(difference(after.first, fresh.first) < 1.0);
    CHECK(difference(after.first, old.first) > 1.0);
}

TEST_CASE("a device without the room for the whole reserve draws all the same") {
    Balls b;
    auto scene = std::make_shared<render::RenderScene>(*b.extract());
    // Three hundred balls of their own with their levels want some 100 MB a buffer; from far away they need a few.
    const render::RenderInstance one = *std::ranges::find(scene->instances, b.ids[2], &render::RenderInstance::entity);
    scene->instances.clear();
    scene->meshes.clear();
    for (std::uint32_t i = 0; i < 300; ++i) {
        render::RenderInstance next = one;
        next.entity = {one.entity.value + 100 + i};
        next.mesh = i;
        scene->meshes.push_back(ball());
        scene->instances.push_back(next);
    }
    const auto picture = [&](render::Renderer& by) {
        std::vector<std::uint8_t> tight;
        for (int i = 0; i < 6; ++i) {
            render::LiveRequest q{.scene = scene, .camera = look({0, 0.5f, 60}, {0, 0.5f, 0}, 40), .width = 480, .height = 270, .ev100 = 14.0f, .cut = i == 0, .read_back = true};
            const auto r = by.live(q);
            REQUIRE_MESSAGE(r.has_value(), r.error().front().message);
            render::LiveResult rest = ok(by.finish_live());
            const auto& pictures = rest.pictures.empty() ? r->pictures : rest.pictures;
            for (const auto& p : pictures) {
                tight.resize(std::size_t{p.width} * p.height * 4);
                for (std::size_t y = 0; y < p.height; ++y) std::memcpy(&tight[y * p.width * 4], p.rgba.data() + y * p.pitch, std::size_t{p.width} * 4);
            }
        }
        REQUIRE(!tight.empty());
        return tight;
    };
    auto device = ok(rhi::Device::create({.label = "no room"}));
    const auto own = ok(render::Renderer::create(device, {.shaders = AETHER_SHADER_DIR})), usual = ok(render::Renderer::create(device, {.shaders = AETHER_SHADER_DIR}));
    const auto with_room = picture(*usual);
    rhi::testing::limit_buffers("no room", 64u << 20);
    CHECK(difference(picture(*own), with_room) < 0.5);
    CHECK(!device.create_buffer({.size = 65u << 20, .label = "over the limit"}).has_value());  // the limit holds
}

TEST_CASE("the room counted for levels keeps no mesh that the scene has given up") {
    Balls b;
    render::RenderScene scene = *b.extract();
    render::LevelRoom room;
    static_cast<void>(room.of(scene));
    for (int i = 0; i < 1000; ++i) {  // as sculpted ground is remade: the same place, a mesh with a new id
        scene.meshes.back() = ball(16, 16);
        const auto counted = room.of(scene);
        CHECK(room.held() <= scene.meshes.size());
        if (i == 999) CHECK(counted == render::LevelRoom().of(scene));
    }
}
