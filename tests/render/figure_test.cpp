// Meshes that joints bend, in the picture, in shadow maps and as rays see them: against the same mesh bent here on the CPU.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <format>
#include <memory>
#include <numbers>

#include "../rhi/metalfx.h"
#include "aether/assets/texture.h"
#include "gpu.h"
#include "posed.h"
#include "ray_scene.h"
#include "shape_watch.h"
#include "view.h"

using namespace test;

namespace {

constexpr float kPi = std::numbers::pi_v<float>;

// A post of 2 m with a square foot. The upper half goes with joint 1, around y = 1 both joints share it.
render::MeshData post() {
    render::MeshData m;
    constexpr std::uint32_t kRings = 24, kSides = 20;
    for (std::uint32_t r = 0; r <= kRings; ++r)
        for (std::uint32_t s = 0; s <= kSides; ++s) {
            const float y = 2.0f * static_cast<float>(r) / kRings, a = 2 * kPi * static_cast<float>(s) / kSides, w = std::clamp((y - 0.7f) / 0.6f, 0.0f, 1.0f);
            const float radius = 0.3f - 0.1f * y / 2;
            m.positions.push_back({radius * std::cos(a), y, radius * std::sin(a)});
            const float l = std::sqrt(1 + 0.05f * 0.05f);
            m.normals.push_back({std::cos(a) / l, 0.05f / l, std::sin(a) / l});
            m.uvs.push_back({static_cast<float>(s) / kSides, y / 2});
            m.skin.push_back(render::skin_vertex({0, 1, 0, 0}, {1 - w, w, 0, 0}));
        }
    for (std::uint32_t r = 0; r < kRings; ++r)
        for (std::uint32_t s = 0; s < kSides; ++s) {
            const std::uint32_t a = r * (kSides + 1) + s, b = a + 1, c = a + kSides + 1, d = c + 1;
            m.indices.insert(m.indices.end(), {a, c, b, b, c, d});
        }
    return m;
}
// The upper joint turned by `angle` about the point (0, 1, 0).
std::vector<Mat4> bent(float angle, float lift = 0) {
    Mat4 up, down;
    up.m[13] = 1 + lift;
    down.m[13] = -1;
    return {Mat4{}, up * compose({}, quat_from_euler(0, 0, angle), {1, 1, 1}) * down};
}
render::MeshData applied(const render::MeshData& m, const std::vector<Mat4>& joints) {
    render::MeshData out = m;
    out.skin.clear();
    for (std::size_t v = 0; v < m.positions.size(); ++v) {
        Mat4 blend;
        blend.m.fill(0);
        for (std::size_t i = 0; i < 4; ++i)
            for (std::size_t k = 0; k < 16; ++k) blend.m[k] += joints[m.skin[v].joints[i]].m[k] * static_cast<float>(m.skin[v].weights[i]) / 65535;
        out.positions[v] = transform_point(blend, m.positions[v]);
        // By the inverse transposed.
        const Mat4 back = affine_inverse(blend);
        const Vec3 n = m.normals[v];
        const Vec3 t{back.m[0] * n.x + back.m[1] * n.y + back.m[2] * n.z, back.m[4] * n.x + back.m[5] * n.y + back.m[6] * n.z, back.m[8] * n.x + back.m[9] * n.y + back.m[10] * n.z};
        const float l = std::sqrt(t.x * t.x + t.y * t.y + t.z * t.z);
        out.normals[v] = {t.x / l, t.y / l, t.z / l};
    }
    return out;
}

using Scene = std::shared_ptr<render::RenderScene>;

// A floor and a wall under a low sun, for shadows, with a lamp.
Scene stage() {
    Stage s;
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Material", R"({"base_color":[0.6,0.6,0.6],"roughness":0.8})"}, {"Transform", R"({"position":[0,-0.5,0],"scale":[12,1,12]})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Material", R"({"base_color":[0.7,0.5,0.4],"roughness":0.8})"}, {"Transform", R"({"position":[-2.5,1.5,-1],"scale":[0.2,3,6]})"}});
    s.add({{"DirectionalLight", R"({"lux":60000})"}, {"Transform", R"({"rotation":[-0.35,0.35,0.1,0.86]})"}});
    s.add({{"PointLight", R"({"lumens":20000,"range":12})"}, {"Transform", R"({"position":[1.5,3,2]})"}});
    return std::make_shared<render::RenderScene>(*s.extract());
}
constexpr std::uint64_t kFigure = 1000, kBody = 2000;

const std::shared_ptr<const render::Mesh>& post_mesh() {
    static const auto mesh = ok(render::Mesh::create("post", post()));
    return mesh;
}
Mat4 stands(float x = 0) { return compose({x, 0, 0}, quat_from_euler(0, 0.4f, 0), {1, 1.1f, 1}); }

std::uint64_t fresh_pose() {
    static std::uint64_t last = 1ull << 40;
    return ++last;
}
// As the extractor would put it there.
void add_figure(render::RenderScene& s, std::vector<Mat4> joints, std::vector<Mat4> before, Mat4 transform, std::uint64_t number = 0, bool visible = true) {
    const auto known = std::ranges::find(s.meshes, post_mesh());
    const auto mesh = static_cast<std::uint32_t>(known - s.meshes.begin());
    if (known == s.meshes.end()) s.meshes.push_back(post_mesh());
    s.materials.push_back({.base_color = {0.2f, 0.4f, 0.8f}, .roughness = 0.5f});
    render::RenderFigure f{.entity = {kFigure + number}, .pose = fresh_pose(), .transform = transform, .previous_transform = transform};
    f.parts.push_back({.entity = {kBody + number}, .mesh = mesh, .first_joint = 0, .visible = visible});
    f.joints = std::move(joints);
    f.previous_joints = std::move(before);
    render::Bounds box = render::transform_bounds(f.joints[0], post_mesh()->joint_bounds()[0].bounds);
    box = render::merge(box, render::transform_bounds(f.joints[1], post_mesh()->joint_bounds()[1].bounds));
    if (visible)
        s.instances.push_back({.entity = {kBody + number}, .mesh = mesh, .part = 0, .material = static_cast<std::uint32_t>(s.materials.size() - 1), .figure = static_cast<std::uint32_t>(s.figures.size()),
                               .transform = transform, .previous_transform = transform, .bounds = render::transform_bounds(transform, box)});
    s.figures.push_back(std::move(f));
}
// The same place and look, but as a mesh of its own.
void add_plain(render::RenderScene& s, const std::vector<Mat4>& joints, const Mat4& transform) {
    const auto mesh = ok(render::Mesh::create("bent on the CPU", applied(post(), joints)));
    s.meshes.push_back(mesh);
    s.materials.push_back({.base_color = {0.2f, 0.4f, 0.8f}, .roughness = 0.5f});
    s.instances.push_back({.entity = {kBody}, .mesh = static_cast<std::uint32_t>(s.meshes.size() - 1), .part = 0, .material = static_cast<std::uint32_t>(s.materials.size() - 1),
                           .transform = transform, .previous_transform = transform, .bounds = render::transform_bounds(transform, mesh->bounds())});
}

// Share of pixels that differ by more than `within`, relative to the larger.
double differing(const render::Image& a, const render::Image& b, double within) {
    REQUIRE(a.width == b.width);
    std::size_t off = 0;
    for (std::uint32_t y = 0; y < a.height; ++y)
        for (std::uint32_t x = 0; x < a.width; ++x) {
            const Vec3 p = pixel(a, x, y), q = pixel(b, x, y);
            const auto apart = [&](float u, float v) { return std::fabs(static_cast<double>(u) - static_cast<double>(v)) > within * std::max({1e-3, std::fabs(static_cast<double>(u)), std::fabs(static_cast<double>(v))}); };
            off += apart(p.x, q.x) || apart(p.y, q.y) || apart(p.z, q.z) ? 1 : 0;
        }
    return static_cast<double>(off) / (static_cast<double>(a.width) * static_cast<double>(a.height));
}

// Means over blocks of `side` pixels. What is found by chance, as the dots in the shadow of glass, is alike only on average.
render::Image coarse(const render::Image& a, std::uint32_t side) {
    render::Image out{.buffer = a.buffer, .width = a.width / side, .height = a.height / side, .channels = a.channels};
    out.values.assign(std::size_t{a.channels} * out.width * out.height, 0);
    for (std::uint32_t y = 0; y < out.height * side; ++y)
        for (std::uint32_t x = 0; x < out.width * side; ++x)
            for (std::size_t c = 0; c < a.channels; ++c)
                out.values[a.channels * (std::size_t{y / side} * out.width + x / side) + c] += a.values[a.channels * (std::size_t{y} * a.width + x) + c] / static_cast<float>(side * side);
    return out;
}

const render::RenderCamera kCamera = look({2.5f, 1.8f, 4}, {-0.4f, 0.9f, 0}, 45);

void same_as_on_the_cpu(const std::vector<Mat4>& joints, const char* what) {
    CAPTURE(what);
    const Scene ours = stage(), theirs = stage();
    add_figure(*ours, joints, joints, stands());
    add_plain(*theirs, joints, stands());
    for (const render::Shadows shadows : {render::Shadows::maps, render::Shadows::rays}) {
        CAPTURE(render::to_string(shadows));
        const auto change = [&](render::RenderRequest& q) { q.settings.shadows = shadows; q.frames = 4; };
        const auto a = draw(ours, kCamera, {Buffer::depth, Buffer::normal, Buffer::direct}, change), b = draw(theirs, kCamera, {Buffer::depth, Buffer::normal, Buffer::direct}, change);
        CHECK(differing(a.images[0], b.images[0], 1e-3) < 1e-3);
        CHECK(differing(a.images[1], b.images[1], 0.02) < 3e-3);
        CHECK(differing(a.images[2], b.images[2], 0.05) < 5e-3);
        if (shadows == render::Shadows::rays) save(a.images[2], std::format("figure_{}", what));
    }
}

}  // namespace

TEST_CASE("a bent mesh looks like the same mesh bent on the CPU, also in shadow maps and to rays, after refits too") {
    same_as_on_the_cpu(bent(0), "straight");
    same_as_on_the_cpu(bent(0.6f), "leaning");    // the same figure: a refit
    same_as_on_the_cpu(bent(-1.8f), "folded");    // far from what the tree was built for
}

namespace {
// A host has drawn just a grey floor, five metres below the camera. Everything in the scene is for rays.
struct PaintedFloor {
    static constexpr std::uint32_t side = 96;
    rhi::Owned<rhi::TextureHandle> color, depth, normal, motion;
    render::LiveRequest view{.scene = {}, .camera = look({0, 5, 0}, {0, 0, 0}, 50), .width = side, .height = side, .ev100 = 5.0f,
                             .settings = {.shadows = render::Shadows::rays, .sky_visibility = false, .ambient_occlusion = false,
                                          .bloom = 0, .local_exposure = 0, .vignette = 0},
                             .cut = true, .read_back = true};

    explicit PaintedFloor(rhi::Device& gpu, float stored_roughness = 0.45f) {
        auto list = ok(gpu.begin_commands(rhi::QueueType::graphics, "paint floor"));
        const auto make = [&](rhi::Format format, std::array<float, 4> clear) {
            auto t = ok(gpu.create_texture({.format = format, .width = side, .height = side, .usage = rhi::TextureUsage::sampled | rhi::TextureUsage::attachment}));
            list.barrier(t, rhi::Use::none, rhi::Use::color_target);
            list.begin_rendering({.colors = {{.texture = t, .clear = clear}}});
            list.end_rendering();
            list.barrier(t, rhi::Use::color_target, rhi::Use::fragment_read);
            return t;
        };
        const float n = view.camera.near_plane, f = view.camera.far_plane;
        color = make(rhi::Format::rgba16_float, {0.5f, 0.5f, 0.5f, 1});
        depth = make(rhi::Format::r32_float, {n * (f / 5 - 1) / (f - n), 0, 0, 0});
        normal = make(rhi::Format::rgba8_unorm, {0.5f, 0.5f, 1, stored_roughness});
        motion = make(rhi::Format::rg16_float, {});
        ok(gpu.wait(ok(gpu.submit(std::move(list)))));
        view.painted = render::PaintedSurfaces{.color = color, .depth = depth, .normal = normal, .motion = motion};
    }

    std::vector<int> draw_floor(render::Renderer& r) const {
        ok(r.live(view));
        const auto result = ok(r.finish_live());
        REQUIRE(result.pictures.size() == 1);
        const auto& p = result.pictures.front();
        std::vector<int> out;
        for (std::uint32_t y = 0; y < side; ++y)
            for (std::uint32_t x = 0; x < side; ++x) out.push_back(std::to_integer<int>(p.rgba[y * p.pitch + x * 4]));
        return out;
    }
};
}  // namespace

TEST_CASE("a painted floor retains the sliver of sun near the dark edge of a soft shadow") {
    if (!device().has(rhi::Capability::ray_query)) return;
    PaintedFloor floor(device());
    Stage s;
    s.add({{"SkyLight", R"({"intensity":0})"}});
    s.add({{"DirectionalLight", R"({"lux":400,"angular_diameter":0.10})"}, {"Transform", R"({"rotation":{"deg":[-90,0,0]}})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[-5,20,0],"scale":[10,0.02,20]})"}});
    floor.view.settings.aerial_perspective = 0;
    floor.view.scene = s.extract();
    const auto picture = floor.draw_floor(renderer());
    // One frame after a cut, before history can conceal holes in the reconstruction.
    // The plate shades x < 0. Its penumbra reaches 20 tan(0.05) = 1 m to
    // either side. Each pixel spans 4.86 cm on the floor, so 11.5 to 14.5
    // pixels inside the edge should still see about 9 to 16 % of the sun.
    constexpr std::size_t side = PaintedFloor::side;
    std::size_t dark = 0, total = 0;
    for (std::size_t y = 4; y < side - 4; ++y) {
        const int black = picture[y * side + 4];
        REQUIRE(picture[y * side + side - 5] > black + 50);
        for (std::size_t x = side / 2 - 15; x < side / 2 - 11; ++x) {
            dark += picture[y * side + x] <= black + 3 ? 1u : 0u;
            ++total;
        }
    }
    MESSAGE("pixels left at full shadow in the penumbra: ", dark, " of ", total);
    CHECK(dark * 10 < total);
}

TEST_CASE("a painted floor needs no second copy of rigid geometry, and shadow maps can still draw it") {
    auto gpu = ok(rhi::Device::create({}));
    if (!gpu.has(rhi::Capability::ray_query)) return;
    auto r = ok(render::Renderer::create(gpu, {.shaders = AETHER_SHADER_DIR}));
    PaintedFloor floor(gpu);
    Stage s;
    s.add({{"PointLight", R"({"lumens":20000,"range":10})"}, {"Transform", R"({"position":[0,4,0]})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,1,0]})"}});
    floor.view.scene = s.extract();
    const auto geometry = [&] { return gpu.memory()[rhi::MemoryCategory::geometry].bytes; };
    const auto before = geometry();
    const auto shadow = [&] {
        const auto picture = floor.draw_floor(*r);
        const std::size_t middle = PaintedFloor::side * PaintedFloor::side / 2 + PaintedFloor::side / 2;
        CHECK(picture[middle] + 30 < picture[middle + PaintedFloor::side / 3]);
    };
    shadow();
    const auto traced = geometry();
    CHECK(traced < before + (1u << 20));  // the minimum shared raster vertex and index store alone would cost 4 MiB
    floor.view.settings.shadows = render::Shadows::maps;
    shadow();  // same scene pointer, now with shadow views and the material and instance tables
    CHECK(geometry() > traced + (3u << 20));
    floor.view.settings.shadows = render::Shadows::rays;
    shadow();
    // Also switch back to native drawing between submissions, without a cut.
    floor.view.read_back = false;
    ok(r->live(floor.view));
    floor.view.cut = false;
    floor.view.painted.reset();
    ok(r->live(floor.view));
    ok(r->finish_live());
}

TEST_CASE("painted texture revisions release both the old model and its mip chain") {
    auto gpu = ok(rhi::Device::create({}));
    if (!gpu.has(rhi::Capability::ray_query)) return;
    auto r = ok(render::Renderer::create(gpu, {.shaders = AETHER_SHADER_DIR}));
    PaintedFloor floor(gpu);
    floor.view.read_back = false;
    const auto base = stage();
    const auto picture = [](std::uint8_t red) {
        auto model = std::make_shared<assets::Model>();
        auto& t = model->textures.emplace_back();
        t.srgb = true;
        t.mips = {{2, 1, {red, 60, 90, 255, 24, 40, 80, 255}}};
        assets::build_mips(t, false);
        return model;
    };
    struct Lifetime {
        std::weak_ptr<const assets::Model> model;
        std::weak_ptr<const assets::MipChain::Levels> mips;
        void released() const {
            CHECK(model.expired());
            CHECK(mips.expired());
        }
    };
    const auto submit = [&](std::vector<render::TextureModel> pictures) {
        auto scene = std::make_shared<render::RenderScene>(*base);
        Lifetime first;
        if (!pictures.empty() && pictures.front().content) {
            const auto& p = pictures.front();
            first = {p.content, p.content->textures.front().mips.share()};
            scene->materials[scene->instances.front().material].textures[render::SurfaceMaterial::base] = {p.handle, 0};
        }
        scene->textures = std::move(pictures);
        floor.view.scene = std::move(scene);
        ok(r->live(floor.view));
        floor.view.cut = false;
        return first;
    };

    // The second handle keeps identical GPU texels resident. Each revision brings its own CPU pixels.
    const auto shared = picture(120);
    auto previous = submit({{1, picture(120)}, {99, shared}});
    struct Revision {
        std::uint64_t id;
        std::uint8_t red;
    };
    for (const auto& [id, red] : {Revision{2, 120}, Revision{3, 120}, Revision{4, 64}, Revision{4, 64}, Revision{4, 90}, Revision{1, 120}}) {
        const auto next = submit({{id, picture(red)}, {99, shared}});
        previous.released();
        previous = next;
    }
    submit({{1, nullptr}});
    previous.released();
    const auto last = submit({{1, picture(40)}});
    submit({});
    last.released();

    // Leaving the host retires its last picture. Ordinary assets still follow the cache budget.
    const auto host = submit({{7, picture(80)}});
    floor.view.painted.reset();
    const auto ordinary = submit({{8, picture(80)}});
    host.released();
    submit({});
    ok(r->finish_live());
    CHECK_FALSE(ordinary.model.expired());
    r->trim();
    ordinary.released();
}

TEST_CASE("a painted floor keeps each lamp across tile masks and shadow memory") {
    if (!device().has(rhi::Capability::ray_query)) return;
    PaintedFloor floor(device(), 0.18f);
    Stage s;
    s.add({{"SkyLight", R"({"intensity":0})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,1,0]})"}});
    const auto scene = s.extract();
    using enum render::LightType;
    // Host lamp layout: falloff and highlight, then the cone exponent (negative for diffuse return).
    const render::RenderLight sun{.type = directional, .direction = {0, -1, 0}, .right = {-2, 2, 1}, .intensity = 8, .half_width = 1, .half_height = 1};
    const render::RenderLight fill{.type = point, .cast_shadows = false, .position = {-1, -1, -1}, .right = {-2, 2, 0}, .up = {-1, 1, 0},
                                   .intensity = 250, .range = 1.8f, .half_width = 1, .half_height = 1};
    const render::RenderLight wash{.type = spot, .cast_shadows = false, .position = {0.9f, 2, 1}, .direction = {0.6f, -0.8f, 0},
                                   .right = {-2, 1.32f, 0}, .up = {0.9f, 1, 0}, .intensity = 600, .range = 4,
                                   .cos_outer = 0.96f, .half_width = 1, .half_height = 1};
    const render::RenderLight bulb{.type = point, .cast_shadows = false, .position = {-1, 1, 1}, .right = {-2, 2, 1},
                                   .intensity = 80, .range = 2, .radius = 0.15f, .half_width = 1, .half_height = 1};
    const render::RenderLight lamp{.type = point, .position = {0, 3, 0}, .right = {-2, 2, 1}, .intensity = 800, .range = 8,
                                   .half_width = 1, .half_height = 1};
    const auto draw = [&](std::vector<render::RenderLight> lights) {
        auto copy = std::make_shared<render::RenderScene>(*scene);
        for (std::size_t i = 0; i < lights.size(); ++i) lights[i].entity = {100 + i};
        copy->lights = std::move(lights);
        floor.view.scene = copy;
        return floor.draw_floor(renderer());
    };
    // Five lamps take the ordinary untiled path. Add lights out of range or pointing away,
    // on either side of the threshold for lamp memory. Leave holes at word boundaries.
    const auto reference = draw({sun, fill, wash, bulb, lamp});
    CHECK(std::ranges::max(reference) > std::ranges::min(reference) + 30);
    for (const std::size_t shadows : {0u, 40u}) {
        CAPTURE(shadows);
        std::vector<render::RenderLight> lights(256, wash);
        for (std::size_t i = 0; i < lights.size(); ++i) {
            lights[i].direction = {0, 1, 0};
            if (i % 2 == 0) lights[i].position.x = 100;
            lights[i].cast_shadows = i >= lights.size() - shadows;
        }
        lights[0] = sun;
        lights[31] = fill;
        lights[32] = wash;
        lights[95] = bulb;
        lights[255] = lamp;
        const auto result = draw(std::move(lights));
        REQUIRE(result.size() == reference.size());
        int difference = 0;
        for (std::size_t i = 0; i < result.size(); ++i) difference = std::max(difference, std::abs(reference[i] - result[i]));
        CHECK(difference <= 1);
    }
    // Zero source radius still casts a shadow. With the blocker ignored,
    // only an explicit zero highlight may remove the glossy return.
    const auto middle = PaintedFloor::side * PaintedFloor::side / 2 + PaintedFloor::side / 2;
    for (auto hard : {sun, lamp}) {
        const auto blocked = draw({hard});
        hard.cast_shadows = false;
        const auto glossy = draw({hard});
        hard.right.z = 0;
        const auto diffuse = draw({hard});
        CHECK(glossy[middle] > diffuse[middle] + 5);
        CHECK(diffuse[middle] > blocked[middle] + 5);
    }
}

TEST_CASE("a painted floor pauses hidden MetalFX after a long rest and resumes through motion and cuts") {
    auto& gpu = device();
    if (!gpu.has(rhi::Capability::temporal_upscaler) || !gpu.has(rhi::Capability::ray_query)) return;
    auto r = ok(render::Renderer::create(gpu, {.shaders = AETHER_SHADER_DIR}));
    PaintedFloor floor(gpu);
    Stage s;
    s.add({{"SkyLight", R"({"intensity":0})"}});
    auto scene = std::make_shared<render::RenderScene>(*s.extract());
    scene->lights.push_back({.type = render::LightType::directional, .cast_shadows = false, .direction = {0, -1, 0}, .intensity = 70});
    auto& q = floor.view;
    q.scene = scene;
    q.width = q.height = PaintedFloor::side * 3 / 2;
    q.settings.resolution_scale = 2.0f / 3;
    const auto target = ok(gpu.create_texture({.format = rhi::Format::rgba16_float, .width = q.width, .height = q.height,
                                               .usage = rhi::TextureUsage::sampled | rhi::TextureUsage::attachment}));
    q.linear = q.count_not_finite = true;
    q.target = target.get();
    std::uint32_t sent = 0, received = 0;
    int previous = 0;
    const auto take = [&](const render::LiveResult& out) {
        for (const auto& p : out.pictures) {
            CAPTURE(received);
            REQUIRE(p.width == q.width);
            REQUIRE(p.height == q.height);
            CHECK(p.not_finite == 0);
            const int center = std::to_integer<int>(p.rgba[p.height / 2 * p.pitch + p.width / 2 * 4]);
            CHECK(center > 32);  // no blank picture during either handoff, including the first frame after a cut
            if (received != 0) CHECK(std::abs(previous - center) < 16);
            previous = center;
            ++received;
        }
    };
    const auto show = [&](bool still) {
        q.painted->still = still;
        q.painted->jitter_before = q.painted->jitter;
        ++sent;
        const auto jitter = still ? render::rest_jitter(sent) : render::frame_jitter(sent);
        q.painted->jitter = {jitter[0], jitter[1]};
        const auto out = ok(r->live(q));
        q.cut = false;
        take(out);
        CHECK(out.upscaler_problem.empty());
        return out.upscaler;
    };
    using enum render::Upscaler;
    CHECK(show(false) == metalfx);
    for (int i = 0; i < 32; ++i) show(true);
    {
        // A stray MetalFX submission here would fail and disable it permanently.
        const BrokenMetalFX broken;
        CHECK(show(true) == own);
    }
    q.camera.transform.m[12] += 0.01f;
    CHECK(show(true) == own);  // camera motion alone wakes it; history is shown while it warms
    for (int i = 0; i < 11; ++i) show(false);
    CHECK(show(false) == metalfx);  // back within twelve moving pictures
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 12; ++j) show(true);
        CHECK(show(false) == metalfx);  // short pauses need no warm-up
    }
    for (int i = 0; i < 32; ++i) show(true);
    CHECK(show(true) == own);
    q.cut = true;
    CHECK(show(false) == metalfx);
    take(ok(r->finish_live()));
    CHECK(received == sent);
}

TEST_CASE("a painted floor skips the meter on a fixed linear target and resumes automatic exposure at the same size") {
    auto gpu = ok(rhi::Device::create({}));
    if (!gpu.has(rhi::Capability::ray_query)) return;
    auto r = ok(render::Renderer::create(gpu, {.shaders = AETHER_SHADER_DIR}));
    PaintedFloor floor(gpu);
    Stage s;
    s.add({{"PointLight", R"({"lumens":20000,"range":10})"}, {"Transform", R"({"position":[0,4,0]})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[1,1,0]})"}});
    auto& q = floor.view;
    q.scene = s.extract();
    const auto target = ok(gpu.create_texture({.format = rhi::Format::rgba16_float, .width = q.width, .height = q.height,
                                               .usage = rhi::TextureUsage::sampled | rhi::TextureUsage::attachment}));
    q.linear = true;
    q.target = target.get();
    q.read_back = false;
    q.ev100 = 14;
    const auto frame = [&](bool metered) {
        const auto out = ok(r->live(q));
        ok(gpu.wait(out.done));
        const auto passes = ok(gpu.timings(out.done));
        CHECK(std::ranges::any_of(passes, [](const auto& t) { return t.name == "window"; }));
        CHECK(std::ranges::any_of(passes, [](const auto& t) { return t.name == "exposure"; }) == metered);
        return out.ev100;
    };
    CHECK(frame(false) == 14);
    const auto used = gpu.memory()[rhi::MemoryCategory::render_target].bytes;
    q.cut = false;
    ok(r->live(q));  // a frame without a brightness readback may still be in flight
    q.ev100.reset();
    const float automatic = frame(true);
    CHECK(automatic < 12);  // a dimly lit floor, not the fixed daylight exposure
    CHECK(gpu.memory()[rhi::MemoryCategory::render_target].bytes > used);
    q.ev100 = 14;
    CHECK(frame(false) == 14);
    q.ev100.reset();
    CHECK(std::fabs(frame(true) - automatic) < 0.1f);
    q.linear = false;
    q.target.reset();
    q.read_back = q.count_not_finite = true;
    ok(r->live(q));
    const auto rest = ok(r->finish_live());
    REQUIRE(rest.pictures.size() == 1);
    CHECK(rest.pictures.front().not_finite == 0);

    // A simultaneous sRGB readback must show the current frame, even if the last display was much darker.
    q.cut = true;
    q.ev100 = 14;
    const auto dim = floor.draw_floor(*r);
    q.ev100 = 5;
    q.linear = true;
    q.target = target.get();
    const auto both = floor.draw_floor(*r);
    q.linear = false;
    q.target.reset();
    const auto ordinary = floor.draw_floor(*r);
    const std::size_t middle = q.width * q.height / 2 + q.width / 2;
    CHECK(ordinary[middle] > dim[middle] + 30);
    CHECK(std::ranges::equal(both, ordinary));
}

TEST_CASE("a painted floor receives the same shadow from a figure and its CPU-bent mesh") {
    if (!device().has(rhi::Capability::ray_query)) return;
    PaintedFloor floor(device());
    Stage s;
    s.add({{"PointLight", R"({"lumens":20000,"range":10})"}, {"Transform", R"({"position":[0,4,0]})"}});
    const auto scene = s.extract();
    std::vector<int> previous;
    for (const float angle : {0.9f, -0.9f}) {
        const auto joints = bent(angle);
        const auto figure = std::make_shared<render::RenderScene>(*scene), plain = std::make_shared<render::RenderScene>(*scene);
        add_figure(*figure, joints, joints, stands());
        add_plain(*plain, joints, stands());
        floor.view.scene = figure;
        const auto ours = floor.draw_floor(renderer());
        floor.view.scene = plain;
        const auto expected = floor.draw_floor(renderer());
        const auto off = [&](const std::vector<int>& other) {
            std::size_t count = 0;
            for (std::size_t i = 0; i < ours.size(); ++i) count += std::abs(ours[i] - other[i]) > 20 ? 1u : 0u;
            return count;
        };
        CHECK(off(expected) < ours.size() / 100);
        if (!previous.empty()) CHECK(off(previous) > ours.size() / 100);  // the shadow actually follows the pose
        previous = ours;
    }
}

TEST_CASE("a figure of glass is bent like any other") {
    const std::vector<Mat4> joints = bent(0.6f), before = bent(0.55f);
    const Scene ours = stage(), theirs = stage(), empty = stage();
    add_figure(*ours, joints, before, stands());
    add_plain(*theirs, joints, stands());
    for (const Scene& s : {ours, theirs}) s->materials.back().opacity = 0.4f;
    for (const render::Shadows shadows : {render::Shadows::maps, render::Shadows::rays}) {
        CAPTURE(render::to_string(shadows));
        const auto change = [&](render::RenderRequest& q) { q.settings.shadows = shadows; q.frames = 4; };
        const auto a = draw(ours, kCamera, {Buffer::hdr}, change), b = draw(theirs, kCamera, {Buffer::hdr}, change), c = draw(empty, kCamera, {Buffer::hdr}, change);
        CHECK(std::ranges::any_of(a.passes, [](const auto& p) { return p.name.contains("transparent"); }));
        CHECK(differing(a.images[0], c.images[0], 0.05) > 0.03);
        if (shadows == render::Shadows::maps) CHECK(differing(a.images[0], b.images[0], 0.05) < 5e-3);
        else save(a.images[0], "figure_of_glass");
    }
    {
        // Whether glass stops a shadow ray hangs on the last bits of where it is hit, and those are others on the GPU than on the CPU. So both
        // shadows have other dots, and must be alike in the mean; one of a figure that leans a little less must not.
        const Scene other = stage();
        add_plain(*other, bent(0.5f), stands());
        other->materials.back().opacity = 0.4f;
        const auto rays = [](render::RenderRequest& q) { q.settings.shadows = render::Shadows::rays; q.frames = 32; };
        const auto mean = [&](const Scene& s) { return coarse(draw(s, kCamera, {Buffer::hdr}, rays).images[0], 16); };
        const render::Image a = mean(ours), b = mean(theirs), c = mean(other);
        CHECK(differing(a, b, 0.02) < 0.01);
        CHECK(differing(c, b, 0.02) > 0.03);
    }
    const auto radiance = [](render::RenderRequest& q) { q.settings.mode = render::Mode::radiance; q.frames = 32; };
    const auto a = draw(ours, kCamera, {Buffer::hdr}, radiance), b = draw(theirs, kCamera, {Buffer::hdr}, radiance);
    const double share = differing(a.images[0], b.images[0], 0.1);
    MESSAGE("in radiance mode ", share, " of the pixels differ by more than a tenth from the same glass bent on the CPU");
    CHECK(share < 0.02);
}

TEST_CASE("the shadow of a figure is where it is now") {
    // The post sinks away: what is lit then is what is lit without it.
    const Scene with = stage(), hidden = stage(), without = stage();
    add_figure(*with, bent(0.5f), bent(0.5f), stands());
    add_figure(*hidden, bent(0.5f), bent(0.5f), stands(), 0, false);
    for (const render::Shadows shadows : {render::Shadows::maps, render::Shadows::rays}) {
        const auto change = [&](render::RenderRequest& q) { q.settings.shadows = shadows; };
        const auto a = draw(with, kCamera, {Buffer::direct}, change), b = draw(hidden, kCamera, {Buffer::direct}, change), c = draw(without, kCamera, {Buffer::direct}, change);
        CHECK(differing(a.images[0], c.images[0], 0.05) > 0.03);
        CHECK(differing(b.images[0], c.images[0], 0.01) == 0);
        // New and hidden, then shown.
        CHECK(differing(draw(hidden, kCamera, {Buffer::direct}, change).images[0], c.images[0], 0.01) == 0);
        CHECK(differing(draw(with, kCamera, {Buffer::direct}, change).images[0], a.images[0], 0.05) < 5e-3);
    }
}

TEST_CASE("a figure that only the camera sees casts no shadow") {
    const Scene seen = stage(), without = stage();
    add_figure(*seen, bent(0.5f), bent(0.5f), stands());
    seen->instances.back().light_visible = false;
    seen->figures.back().parts.back().light_visible = false;
    for (const render::Shadows shadows : {render::Shadows::maps, render::Shadows::rays}) {
        const auto change = [&](render::RenderRequest& q) { q.settings.shadows = shadows; };
        const auto a = draw(seen, kCamera, {Buffer::direct, Buffer::depth}, change), b = draw(without, kCamera, {Buffer::direct, Buffer::depth}, change);
        std::size_t there = 0, shaded = 0;
        for (std::uint32_t y = 0; y < a.images[0].height; ++y)
            for (std::uint32_t x = 0; x < a.images[0].width; ++x) {
                const bool its_own = pixel(a.images[1], x, y).x != pixel(b.images[1], x, y).x;
                there += its_own ? 1 : 0;
                shaded += !its_own && pixel(a.images[0], x, y).y != pixel(b.images[0], x, y).y ? 1 : 0;
            }
        CHECK(there > 500);
        CHECK(shaded == 0);
    }
}

namespace {
// The post as it came, on the GPU, for Posed alone.
struct PostOnGpu {
    rhi::Owned<rhi::BufferHandle> positions, attributes;
    render::Posed::Source source;
    PostOnGpu() {
        const render::MeshData& m = post_mesh()->data();
        std::vector<float> packed;
        for (std::size_t v = 0; v < m.positions.size(); ++v) packed.insert(packed.end(), {m.normals[v].x, m.normals[v].y, m.normals[v].z, m.uvs[v][0], m.uvs[v][1], 0, 0, 0, 0});
        const auto buffer = [&](std::uint64_t size) { return ok(device().create_buffer({.size = size, .label = "vertices"})); };
        positions = buffer(m.positions.size() * 12);
        attributes = buffer(packed.size() * 4);
        auto list = ok(device().begin_commands());
        list.update_buffer(positions, 0, std::as_bytes(std::span(m.positions)));
        list.update_buffer(attributes, 0, std::as_bytes(std::span(packed)));
        list.barrier(rhi::Use::copy_write, rhi::Use::compute_read);
        ok(device().wait(ok(device().submit(std::move(list)))));
        source = {.positions = ok(device().buffer_descriptor(positions)), .attributes = ok(device().buffer_descriptor(attributes)), .first_vertex = [](std::uint64_t) { return 0u; }};
    }
};
}  // namespace

TEST_CASE("the vertices of the picture before are those of its pose, from the scene or from the last live picture") {
    const PostOnGpu gpu;
    auto posed = ok(render::Posed::create(device(), AETHER_SHADER_DIR));
    const auto n = static_cast<std::uint32_t>(post_mesh()->data().positions.size());
    // How far the furthest vertex is from where `now` and `before` put it.
    const auto off = [&](const Scene& s, const Scene& was, float now, float before) {
        auto list = ok(device().begin_commands());
        ok(posed.prepare(list, *s, was.get(), gpu.source));
        const auto back = ok(device().create_buffer({.size = std::uint64_t{n} * 24, .memory = rhi::MemoryType::readback, .label = "posed, read back"}));
        list.barrier(rhi::Use::compute_write | rhi::Use::vertex_read, rhi::Use::copy_read);
        list.copy_buffer(posed.buffer(), std::uint64_t{posed.part({kBody}).first} * 4, back, 0, std::uint64_t{n} * 24);
        ok(device().wait(ok(device().submit(std::move(list)))));
        const auto bytes = ok(device().map(back));
        std::vector<Vec3> found(std::size_t{n} * 2);
        std::memcpy(found.data(), bytes.data(), found.size() * sizeof(Vec3));
        const auto a = applied(post(), bent(now)).positions, b = applied(post(), bent(before)).positions;
        float worst = 0;
        for (std::size_t v = 0; v < n; ++v)
            for (const auto& [p, q] : {std::pair{found[v], a[v]}, {found[n + v], b[v]}}) worst = std::max({worst, std::fabs(p.x - q.x), std::fabs(p.y - q.y), std::fabs(p.z - q.z)});
        return worst;
    };
    const auto figure = [](float now, float before) {
        const Scene s = stage();
        add_figure(*s, bent(now), bent(before), stands());
        return s;
    };
    const Scene first = figure(0.2f, 0.1f), second = figure(0.5f, 0.45f);
    CHECK(off(first, nullptr, 0.2f, 0.1f) < 1e-5f);
    CHECK(off(second, first, 0.5f, 0.2f) < 1e-5f);    // live: what was shown, not what the tick says
    CHECK(posed.moving());
    CHECK(off(second, second, 0.5f, 0.5f) < 1e-5f);   // shown again
    CHECK_FALSE(posed.moving());
    CHECK(off(second, nullptr, 0.5f, 0.45f) < 1e-5f);  // a capture in between
    CHECK(off(second, second, 0.5f, 0.5f) < 1e-5f);
    // One that was not there before has not moved.
    CHECK(off(second, stage(), 0.5f, 0.5f) < 1e-5f);
}

TEST_CASE("bending and hiding are refits; what was hidden at the build costs one more when it is shown") {
    if (!device().has(rhi::Capability::ray_query)) return;
    auto rays = ok(render::RayScene::create(device()));
    auto posed = ok(render::Posed::create(device(), AETHER_SHADER_DIR));
    const PostOnGpu gpu;
    const auto show = [&](std::initializer_list<std::pair<float, bool>> figures) {
        const Scene s = stage();
        std::uint64_t number = 0;
        for (const auto& [angle, visible] : figures) add_figure(*s, bent(angle), bent(angle), stands(static_cast<float>(number)), number, visible), ++number;
        auto list = ok(device().begin_commands());
        ok(posed.prepare(list, *s, nullptr, gpu.source));
        const auto stats = ok(rays.update(list, s, posed, 16, false)).stats;
        ok(device().wait(ok(device().submit(std::move(list)))));
        return stats;
    };
    CHECK(show({{0.0f, true}, {0.0f, true}}).built >= 2);  // with floor and wall, which share a mesh
    const auto bends = show({{0.1f, true}, {0.0f, true}});
    CHECK(bends.built == 0);
    CHECK(bends.refitted == 2);  // each has a new pose number here
    CHECK(bends.rebuilt == 0);
    const auto hides = show({{0.1f, false}, {0.0f, true}});
    CHECK(hides.built == 0);
    CHECK(hides.refitted == 2);
    CHECK(hides.rebuilt == 0);
    const auto back = show({{0.1f, true}, {0.0f, true}});
    CHECK(back.built == 0);
    CHECK(back.rebuilt == 0);
    // One that leaves takes nothing of the others with it. One that comes hidden is built again once, when it is first shown.
    CHECK(show({{0.1f, true}}).built == 0);
    CHECK(show({{0.1f, true}, {0.5f, false}}).built == 1);
    const auto appears = show({{0.1f, true}, {0.5f, true}});
    CHECK(appears.built == 0);
    CHECK(appears.rebuilt == 1);
    CHECK(show({{0.1f, true}, {0.5f, false}}).rebuilt == 0);
    CHECK(show({{0.1f, true}, {0.5f, true}}).rebuilt == 0);
}

TEST_CASE("rays are sent to the glowing parts of a figure that hang on one joint, and those parts are where the joint takes them") {
    if (!device().has(rhi::Capability::ray_query)) return;
    auto rays = ok(render::RayScene::create(device()));
    auto posed = ok(render::Posed::create(device(), AETHER_SHADER_DIR));
    const PostOnGpu gpu;
    // The post in three parts of 320 triangles: the foot goes with joint 0, the head with joint 1, and what is between them bends.
    render::MeshData data = post();
    data.parts = {{0, 960}, {960, 960}, {1920, 960}};
    const auto mesh = ok(render::Mesh::create("post in three parts", std::move(data)));
    enum : std::uint8_t { kFoot = 1, kMiddle = 2, kHead = 4 };
    const auto show = [&](float angle, unsigned glows, bool visible = true, bool lights = true) {
        const Scene s = stage();
        s->meshes.push_back(mesh);
        const auto number = static_cast<std::uint32_t>(s->meshes.size() - 1);
        render::RenderFigure f{.entity = {kFigure}, .pose = fresh_pose(), .transform = stands(), .previous_transform = stands()};
        f.parts.push_back({.entity = {kBody}, .mesh = number, .first_joint = 0, .visible = visible});
        f.joints = f.previous_joints = bent(angle);
        for (std::uint32_t part = 0; part < 3 && visible; ++part) {
            const Vec3 nits = (glows >> part & 1) != 0 ? Vec3{500, 500, 100} : Vec3{};
            s->materials.push_back({.base_color = {0.2f, 0.4f, 0.8f}, .emissive = nits, .roughness = 0.5f, .emissive_lights = lights});
            s->instances.push_back({.entity = {kBody}, .mesh = number, .part = part, .material = static_cast<std::uint32_t>(s->materials.size() - 1), .figure = 0,
                                    .transform = stands(), .previous_transform = stands(), .bounds = {{-3, 0, -3}, {3, 3, 3}}});
        }
        s->figures.push_back(std::move(f));
        auto list = ok(device().begin_commands());
        ok(posed.prepare(list, *s, nullptr, gpu.source));
        const auto frame = ok(rays.update(list, s, posed, 16, false));
        std::pair<std::uint32_t, float> out{frame.stats.emissive_triangles, 0};
        for (const radiance::RtChange& c : frame.changes) out.second = std::max(out.second, c.glow_moved);
        ok(device().wait(ok(device().submit(std::move(list)))));
        return out;
    };
    CHECK(show(0, kHead).first == 320);
    // The head turns around y = 1. The first corner of its highest ring but one is 11/12 m above that, 0.2 + 0.1 / 24 m from the axis.
    const double lever = std::hypot(11.0 / 12, 0.2 + 0.1 / 24) * 2 * std::sin(0.05);
    const auto turned = show(0.1f, kHead);
    CHECK(turned.first == 320);
    CHECK(static_cast<double>(turned.second) > 0.9 * lever);
    CHECK(static_cast<double>(turned.second) < 1.1 * lever);  // the figure is a tenth taller than its mesh
    CHECK(show(0.1f, kHead).second == 0);
    CHECK(show(0.1f, kFoot).first == 320);
    CHECK(show(0.4f, kFoot).second == 0);  // that joint rests
    CHECK(show(0.4f, kFoot | kMiddle | kHead).first == 640);
    CHECK(show(0.4f, kMiddle).first == 0);
    CHECK(show(0.4f, kHead, false).first == 0);
    CHECK(show(0.4f, kHead, true, false).first == 0);
    CHECK(show(0.4f, kHead).first == 320);
}

namespace {
// What the motion buffer should hold, worked out here: the figure's triangles as they are now, drawn at the centre of every
// pixel, and where the same point of the surface was before.
struct Expected {
    struct Pixel {
        float depth = 0, x = 0, y = 0;  // metres; pixels, back to where it was, y down
        float share = 0;                // of the upper joint in what is seen there
    };
    std::vector<Pixel> pixels = std::vector<Pixel>(256 * 256);
    const Pixel& at(std::uint32_t x, std::uint32_t y) const { return pixels[y * 256 + x]; }
};
Expected expected_motion(const std::vector<Mat4>& now, const std::vector<Mat4>& before, const Mat4& transform, const Mat4& previous_transform) {
    const render::MeshData mesh = post(), a = applied(mesh, now), b = applied(mesh, before);
    const auto& c = kCamera.transform.m;
    const float slope = std::tan(kCamera.fov_y / 2);
    // Pixel, and depth along the viewing direction.
    const auto project = [&](Vec3 p) {
        const Vec3 d{p.x - c[12], p.y - c[13], p.z - c[14]};
        const float depth = -(d.x * c[8] + d.y * c[9] + d.z * c[10]);
        return Vec3{((d.x * c[0] + d.y * c[1] + d.z * c[2]) / (depth * slope) + 1) * 128, (1 - (d.x * c[4] + d.y * c[5] + d.z * c[6]) / (depth * slope)) * 128, depth};
    };
    Expected out;
    for (std::size_t t = 0; t < mesh.indices.size(); t += 3) {
        std::array<Vec3, 3> corner, was;
        std::array<float, 3> upper{};
        for (std::size_t i = 0; i < 3; ++i) {
            const std::uint32_t v = mesh.indices[t + i];
            corner[i] = project(transform_point(transform, a.positions[v]));
            was[i] = transform_point(previous_transform, b.positions[v]);
            upper[i] = static_cast<float>(mesh.skin[v].weights[1]) / 65535;
        }
        const auto edge = [](Vec3 p, Vec3 q, float x, float y) { return (q.x - p.x) * (y - p.y) - (q.y - p.y) * (x - p.x); };
        const float area = edge(corner[0], corner[1], corner[2].x, corner[2].y);
        if (std::fabs(area) < 1e-6f) continue;
        const auto low = [](float v) { return static_cast<std::uint32_t>(std::clamp(v - 1, 0.0f, 255.0f)); };
        for (std::uint32_t y = low(std::min({corner[0].y, corner[1].y, corner[2].y})); y <= low(std::max({corner[0].y, corner[1].y, corner[2].y}) + 2); ++y)
            for (std::uint32_t x = low(std::min({corner[0].x, corner[1].x, corner[2].x})); x <= low(std::max({corner[0].x, corner[1].x, corner[2].x}) + 2); ++x) {
                const float px = static_cast<float>(x) + 0.5f, py = static_cast<float>(y) + 0.5f;
                std::array<float, 3> w{edge(corner[1], corner[2], px, py) / area, edge(corner[2], corner[0], px, py) / area, edge(corner[0], corner[1], px, py) / area};
                if (w[0] < 0 || w[1] < 0 || w[2] < 0) continue;
                float whole = 0;
                for (std::size_t i = 0; i < 3; ++i) whole += w[i] /= corner[i].z;  // straight in space, not on the screen
                Expected::Pixel& pixel = out.pixels[y * 256 + x];
                if (pixel.depth != 0 && pixel.depth <= 1 / whole) continue;
                Vec3 there{};
                float share = 0;
                for (std::size_t i = 0; i < 3; ++i) {
                    const float k = w[i] / whole;
                    there = {there.x + was[i].x * k, there.y + was[i].y * k, there.z + was[i].z * k};
                    share += upper[i] * k;
                }
                const Vec3 back = project(there);
                pixel = {1 / whole, back.x - px, back.y - py, share};
            }
    }
    return out;
}
}  // namespace

TEST_CASE("motion is that of each point of the surface, also where two joints share it") {
    struct Move {
        std::string name;
        std::vector<Mat4> now, before;
        Mat4 transform, previous_transform;
    };
    const Mat4 here = stands(), there = compose({-0.12f, 0, 0.05f}, quat_from_euler(0, 0.3f, 0), {1, 1.1f, 1});
    for (const Move& m : {Move{"lifted", bent(0, 0.1f), bent(0), here, here}, Move{"turned", bent(0.5f), bent(0.3f), here, here},
                          Move{"turned and walking", bent(-0.4f, 0.05f), bent(-0.1f), here, there}, Move{"only walking", bent(0.3f), bent(0.3f), here, there}}) {
        CAPTURE(m.name);
        const Scene s = stage();
        add_figure(*s, m.now, m.before, m.transform);
        s->figures.back().previous_transform = s->instances.back().previous_transform = m.previous_transform;
        const auto r = draw(s, kCamera, {Buffer::motion, Buffer::depth}, [](render::RenderRequest& q) { q.frames = 1; });  // the first looks at the centres of the pixels
        const Expected want = expected_motion(m.now, m.before, m.transform, m.previous_transform);
        // By how much joints count: one alone, or both.
        std::array<std::size_t, 2> compared{};
        std::array<double, 2> worst{}, moved{};
        for (std::uint32_t y = 1; y < 255; ++y)
            for (std::uint32_t x = 1; x < 255; ++x) {
                const Expected::Pixel& p = want.at(x, y);
                if (p.depth == 0 || std::fabs(pixel(r.images[1], x, y).x - p.depth) > 0.02f) continue;
                bool inside = true;
                for (std::uint32_t j = y - 1; j <= y + 1; ++j)
                    for (std::uint32_t i = x - 1; i <= x + 1; ++i) {
                        const Expected::Pixel& q = want.at(i, j);
                        inside = inside && q.depth != 0 && std::fabs(q.depth - p.depth) < 0.1f;
                    }
                if (!inside) continue;  // the outline
                const Vec3 found = pixel(r.images[0], x, y);
                const float off = std::hypot(found.x - p.x, found.y - p.y);
                const std::size_t both = p.share > 0.02f && p.share < 0.98f ? 1 : 0;
                ++compared[both];
                worst[both] = std::max(worst[both], static_cast<double>(off));
                moved[both] = std::max(moved[both], static_cast<double>(std::hypot(p.x, p.y)));
            }
        MESSAGE(m.name, ": one joint ", compared[0], " pixels, off by at most ", worst[0], " of ", moved[0], "; both ", compared[1], " pixels, ", worst[1], " of ", moved[1]);
        CHECK(compared[0] > 1000);
        CHECK(compared[1] > 500);
        CHECK(moved[1] > 1);  // there is something to get wrong
        CHECK(worst[0] < 0.02);
        CHECK(worst[1] < 0.02);
    }
    // The light in a still does not depend on where they were: its frames are of one moment. Bounced light alone, of a wall that glows.
    const auto lit = [&](const std::vector<Mat4>& before) {
        Stage night;
        night.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Material", R"({"base_color":[0.6,0.6,0.6],"roughness":0.8})"}, {"Transform", R"({"position":[0,-0.5,0],"scale":[12,1,12]})"}});
        night.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Material", R"({"base_color":[0,0,0],"emissive_color":[1,0.8,0.6],"emissive_nits":500})"}, {"Transform", R"({"position":[-2.5,1.5,-1],"scale":[0.2,3,6]})"}});
        const Scene s = std::make_shared<render::RenderScene>(*night.extract());
        add_figure(*s, bent(-0.4f, 0.05f), before, here);
        return draw(s, kCamera, {Buffer::indirect, Buffer::motion}, [](render::RenderRequest& q) { q.frames = 8, q.settings.mode = render::Mode::radiance; }).images;
    };
    const auto came = lit(bent(-0.3f, 0.05f)), stood = lit(bent(-0.4f, 0.05f)), again = lit(bent(-0.4f, 0.05f));
    double off = 0, chance = 0, light = 0;
    for (std::uint32_t y = 0; y < 256; ++y)
        for (std::uint32_t x = 0; x < 256; ++x) {
            if (std::hypot(pixel(came[1], x, y).x, pixel(came[1], x, y).y) < 0.5f) continue;
            const auto green = [&](const std::vector<render::Image>& of) { return static_cast<double>(pixel(of[0], x, y).y); };
            off += std::fabs(green(came) - green(stood)), chance += std::fabs(green(again) - green(stood)), light += green(stood);
        }
    MESSAGE("bounced light where a figure has moved differs by ", 100 * off / light, " % from that on one that stood there before, and by chance by ", 100 * chance / light, " %");
    REQUIRE(light > 0);
    CHECK(off < 0.05 * light);  // was 108 %
    // And nothing moves once the pose stays.
    const Scene still = stage();
    add_figure(*still, bent(0, 0.1f), bent(0, 0.1f), stands());
    const auto c = draw(still, kCamera, {Buffer::motion});
    double most = 0;
    for (std::uint32_t y = 0; y < 256; ++y)
        for (std::uint32_t x = 0; x < 256; ++x) most = std::max(most, static_cast<double>(std::fabs(pixel(c.images[0], x, y).y)));
    CHECK(most < 1e-3);
}

TEST_CASE("many figures come and go in the live picture") {
    // Twenty with poses of their own, then five, then thirty: places are given back and the buffer grows.
    std::uint64_t tick = 0;
    for (const int count : {20, 5, 30, 0, 3}) {
        for (int frame = 0; frame < 3; ++frame, ++tick) {
            const Scene s = stage();
            for (int i = 0; i < count; ++i)
                add_figure(*s, bent(std::sin(static_cast<float>(tick) * 0.3f + static_cast<float>(i))), bent(0), stands(static_cast<float>(i % 6) - 3), static_cast<std::uint64_t>(i));
            std::ranges::sort(s->figures, {}, &render::RenderFigure::entity);
            const auto out = ok(renderer().live({.scene = s, .camera = kCamera, .width = 256, .height = 256, .ev100 = 13.0f, .settings = {.mode = frame == 1 ? render::Mode::fast : render::Mode::radiance}}));
            (void)out;
        }
    }
    // After all that, the poses are still right.
    same_as_on_the_cpu(bent(1.0f), "after");
}

TEST_CASE("the measure of a tree's wear rises with the distance from the pose it was built for") {
    std::vector<render::Bounds> line, folded;
    for (int i = 0; i < 32; ++i) {
        const float x = static_cast<float>(i), y = i < 16 ? static_cast<float>(i) : static_cast<float>(31 - i);
        line.push_back({{x, 0, 0}, {x + 1, 1, 1}});
        folded.push_back({{y, i < 16 ? 0.0f : 1.2f, 0}, {y + 1, i < 16 ? 1.0f : 2.2f, 1}});
    }
    render::ShapeWatch w;
    w.look(line, true);
    CHECK(w.wear() == 1);
    w.look(line, false);
    CHECK(w.wear() == doctest::Approx(1));
    CHECK_FALSE(w.worn());
    // Neighbours thrown apart: every node of the old tree now spans all.
    std::vector<render::Bounds> mixed = line;
    for (std::size_t i = 0; i < mixed.size(); ++i) mixed[i] = line[i * 13 % 32];
    w.look(mixed, false);
    CHECK(w.wear() > 2);
    CHECK(w.worn());
    const std::uint64_t before = w.number();
    w.renew();
    CHECK(w.number() != before);
    w.look(mixed, false);
    CHECK(w.wear() == doctest::Approx(1));
    w.look(folded, false);
    CHECK(w.wear() >= 1);
}
