// Imported meshes, materials and textures in the picture and in what rays see.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <format>
#include <limits>
#include <memory>

#include "../assets/gltf_builder.h"
#include "aether/assets/database.h"
#include "aether/assets/scene.h"
#include "aether/assets/types.h"
#include "aether/render/asset_source.h"
#include "aether/render/framing.h"
#include "finite.h"
#include "gpu.h"
#include "ray_scene.h"

using namespace test;

namespace {

float linear(int srgb) {
    const double v = srgb / 255.0;
    return static_cast<float>(v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4));
}

// A project directory with its database, and a world that names what is in it.
struct Project {
    TempDir dir;
    Logger logger;
    JobSystem jobs{2};
    std::unique_ptr<assets::AssetDatabase> db;
    render::AssetSource source{[this] { return db.get(); }};
    Stage s;
    explicit Project(assets::TextureCompression compression = assets::TextureCompression::none)
        : db(ok(assets::AssetDatabase::open({.root = dir.path, .cache_dir = {}, .settings = {.compression = compression}}, jobs, &logger))) {
        s.extractor = render::Extractor(&source);
    }
    void file(const std::string& name, const std::string& bytes) {
        dir.write(name, bytes);
        ok(db->import_now(name));
    }
};

// 4 x 4 texels of up to four colours, one per quarter: top left, top right, bottom left, bottom right.
std::string quarters(std::array<std::array<std::uint8_t, 4>, 4> c) {
    std::vector<std::uint8_t> rgba;
    for (std::size_t y = 0; y < 4; ++y)
        for (std::size_t x = 0; x < 4; ++x) rgba.insert(rgba.end(), c[y / 2 * 2 + x / 2].begin(), c[y / 2 * 2 + x / 2].end());
    return png(4, 4, rgba);
}
std::string plain(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a = 255) { return quarters({{{r, g, b, a}, {r, g, b, a}, {r, g, b, a}, {r, g, b, a}}}); }

std::size_t texture(Gltf& g, const std::string& image) {
    if (!g.doc.find("samplers")) g.add("samplers", json(R"({"magFilter":9728,"minFilter":9728})"));
    const std::size_t view = g.view(image.data(), image.size());
    const std::size_t source = g.add("images", json(std::format(R"({{"bufferView":{},"mimeType":"image/png"}})", view)));
    return g.add("textures", json(std::format(R"({{"sampler":0,"source":{}}})", source)));
}
// A square facing +Z between two values of x, y from -1 to 1, the whole texture on it.
std::string square(Gltf& g, float x0, float x1, std::size_t material) {
    const std::vector<float> p{x0, 1, 0, x1, 1, 0, x0, -1, 0, x1, -1, 0}, n{0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1}, uv{0, 0, 1, 0, 0, 1, 1, 1};
    const auto position = g.accessor(p, "VEC3", 3);
    Json list = *g.doc.find("accessors");
    Json::Array changed = *list.as_array();
    changed[position].set("min", Json(Json::Array{x0, -1, 0})).set("max", Json(Json::Array{x1, 1, 0}));
    g.doc.set("accessors", Json(std::move(changed)));
    const auto normal = g.accessor(n, "VEC3", 3), at = g.accessor(uv, "VEC2", 2), index = g.accessor(std::vector<std::uint16_t>{0, 2, 1, 1, 2, 3}, "SCALAR", 1);
    return std::format(R"({{"attributes":{{"POSITION":{},"NORMAL":{},"TEXCOORD_0":{}}},"indices":{},"material":{}}})", position, normal, at, index, material);
}
void mesh(Gltf& g, const std::string& name, const std::string& primitives) {
    const auto m = g.add("meshes", json(std::format(R"({{"name":"{}","primitives":[{}]}})", name, primitives)));
    g.add("nodes", json(std::format(R"({{"mesh":{}}})", m)));
}

const render::RenderCamera kFront = look({0, 0, 5}, {0, 0, 0}, 30);  // sees 2.68 m, 256 pixels

bool near(Vec3 a, Vec3 b, float by) { return std::fabs(a.x - b.x) <= by && std::fabs(a.y - b.y) <= by && std::fabs(a.z - b.z) <= by; }

}  // namespace

TEST_CASE("pending ray albedo uses the last mip only for an amplified texture") {
    // No upload timing dependency. The first map represents 0.4 paint at
    // strength 0.6 over a scan of mean 0.25. Its stored multiplier is 1.12.
    auto model = std::make_shared<assets::Model>();
    model->textures.resize(6);
    model->textures[0].mips = {{2, 1, {45, 45, 45, 255, 137, 137, 137, 255}}, {1, 1, {91, 91, 91, 255}}};
    model->textures[1].srgb = true;
    model->textures[1].mips = {{1, 1, {128, 64, 8, 17}}};
    model->textures[2].mips = {{2, 1, {255, 0, 0, 255, 0, 0, 0, 255}}};
    model->textures[3].mips = {{1, 1, {}}};  // metadata only
    model->textures[4].format = assets::TextureFormat::bc7;
    model->textures[4].mips = {{1, 1, assets::LargeVector<std::uint8_t>(16, 0)}};
    auto other = std::make_shared<assets::Model>();
    other->textures.resize(1);
    other->textures[0].mips = {{1, 1, {0, 0, 0, 255}}};

    render::RenderScene scene;
    render::SurfaceMaterial m;
    m.base_color = {1.12f, 1.12f, 1.12f};
    auto& base = m.textures[render::SurfaceMaterial::base];
    base = {11, 0};
    CHECK(render::ray_base_color(scene, m, false) == m.base_color);
    scene.textures = {{3, other}, {7, nullptr}, {11, model}};
    CHECK(near(render::ray_base_color(scene, m, false), {.4f, .4f, .4f}, .001f));
    CHECK(render::ray_base_color(scene, m, true) == m.base_color);  // the descriptor now supplies the sample
    m.base_color = {.8f, .5f, 51.f};
    base = {11, 1};
    CHECK(near(render::ray_base_color(scene, m, false), {.8f * linear(128), .5f * linear(64), 51 * linear(8)}, 1e-6f));
    CHECK(render::ray_base_color(scene, m, true) == m.base_color);
    base = {3, 0};
    CHECK(render::ray_base_color(scene, m, false) == Vec3{});
    for (const auto ref : std::array<render::SurfaceTexture, 9>{{{}, {7, 0}, {9, 0}, {17, 0}, {11, 2}, {11, 3}, {11, 4}, {11, 5}, {11, 6}}}) {
        base = ref;
        CHECK(render::ray_base_color(scene, m, false) == m.base_color);
    }
    base = {11, 1};
    m.base_color = {1, .5f, .75f};
    CHECK(render::ray_base_color(scene, m, false) == m.base_color);

    // 0.2 paint at 60% detail, neutral texel 0.25. The encoded multiplier
    // is below one, but showing it raw would be 2.8 times too bright.
    base = {11, 0};
    m.base_color = {.56f, .56f, .56f};
    const auto plain_paint = m;
    CHECK(render::ray_base_color(scene, plain_paint, false) == m.base_color);
    m.ray_base_average = true;
    CHECK(m != plain_paint);
    CHECK(near(render::ray_base_color(scene, m, false), {.2f, .2f, .2f}, .001f));
    CHECK(render::ray_base_color(scene, m, true) == m.base_color);
    base = {11, 1};
    CHECK(near(render::ray_base_color(scene, m, false), {.56f * linear(128), .56f * linear(64), .56f * linear(8)}, 1e-6f));
    base = {11, 3};
    CHECK(render::ray_base_color(scene, m, false) == m.base_color);
}

TEST_CASE("a model keeps its submeshes' materials and textures") {
    Project p;
    Gltf g;
    const auto colors = texture(g, quarters({{{255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {188, 188, 188, 255}}}));
    const auto rough_metal = texture(g, plain(0, 128, 255));
    const auto glow = texture(g, plain(255, 0, 0));
    g.add("materials", json(std::format(R"({{"pbrMetallicRoughness":{{"baseColorTexture":{{"index":{}}},"baseColorFactor":[1,1,0.5,1],"metallicRoughnessTexture":{{"index":{}}},"roughnessFactor":0.5,"metallicFactor":1}}}})", colors, rough_metal)));
    g.add("materials", json(std::format(R"({{"pbrMetallicRoughness":{{"baseColorFactor":[0.2,0.4,0.6,1],"metallicFactor":0}},"emissiveTexture":{{"index":{}}},"emissiveFactor":[0.5,0.5,0.5]}})", glow)));
    mesh(g, "both", square(g, -1, 0, 0) + "," + square(g, 0, 1, 1));
    p.file("two.glb", g.glb());
    const EntityId id = p.s.add({{"MeshRenderer", R"({"mesh":"two.glb#mesh/both"})"}});
    const auto scene = p.s.extract();
    REQUIRE(scene->issues.empty());
    CHECK(scene->instances.size() == 2);
    const auto r = draw(scene, kFront, {Buffer::albedo, Buffer::roughness, Buffer::metallic, Buffer::emissive});
    const auto at = [&](std::size_t image, double x, double y) { return pixel(r.images[image], static_cast<std::uint32_t>(128 + x * 256 / 2.68), static_cast<std::uint32_t>(128 - y * 256 / 2.68)); };
    CHECK(near(at(0, -0.75, 0.5), {1, 0, 0}, 0.01f));
    CHECK(near(at(0, -0.25, 0.5), {0, 1, 0}, 0.01f));
    CHECK(near(at(0, -0.75, -0.5), {0, 0, 0.5f}, 0.01f));
    CHECK(near(at(0, -0.25, -0.5), {linear(188), linear(188), linear(188) / 2}, 0.01f));
    CHECK(near(at(0, 0.5, 0), {0.2f, 0.4f, 0.6f}, 0.01f));
    CHECK(at(1, -0.5, 0.5).x == doctest::Approx(0.25).epsilon(0.02));
    CHECK(at(2, -0.5, 0.5).x == doctest::Approx(1).epsilon(0.01));
    CHECK(at(2, 0.5, 0.5).x == 0);
    const Vec3 emitted = at(3, 0.5, 0.5);
    CHECK(emitted.x > 0);
    CHECK(emitted.y == 0);
    CHECK(at(3, -0.5, 0.5).x == 0);

    SUBCASE("the entity's own material is for all of it, with textures of its own") {
        p.file("wall.png", plain(255, 188, 0));
        p.s.patch(id, "Material", R"({"base_color":[0.5,1,1],"base_color_texture":"wall.png","roughness":1})");
        const auto own = p.s.extract();
        CHECK(own->issues.empty());
        const auto image = draw(own, kFront, {Buffer::albedo}).images[0];
        CHECK(near(pixel(image, 80, 128), {0.5f, linear(188), 0}, 0.01f));
        CHECK(near(pixel(image, 180, 128), {0.5f, linear(188), 0}, 0.01f));
    }
    SUBCASE("a material asset is for all of it") {
        const auto found = p.db->search({.type = assets::AssetType::material});
        REQUIRE(found.items.size() == 2);
        p.s.patch(id, "MeshRenderer", std::format(R"({{"material":"{}"}})", found.items[1].ref));
        const auto image = draw(p.s.extract(), kFront, {Buffer::albedo}).images[0];
        CHECK(near(pixel(image, 80, 128), pixel(image, 180, 128), 0.01f));
    }
    SUBCASE("what is not there is reported") {
        p.s.patch(id, "Material", R"({"normal_texture":"none.png"})");
        p.s.patch(id, "MeshRenderer", R"({"material":"nothing.glb#material/x"})");
        CHECK(p.s.extract()->issue_count == 2);
    }
}

TEST_CASE("normal maps turn the normal, also on mirrored and unscaled-tangent meshes") {
    Project p;
    Gltf g;
    // (0.6, 0, 0.8) and (0, 0.6, 0.8): to the texture's right, and up.
    const auto right = texture(g, plain(204, 128, 230)), up = texture(g, plain(128, 204, 230));
    for (const auto t : {right, up}) g.add("materials", json(std::format(R"({{"normalTexture":{{"index":{}}}}})", t)));
    mesh(g, "a", square(g, -1, 0, 0) + "," + square(g, 0, 1, 1));
    p.file("bumpy.glb", g.glb());
    const EntityId id = p.s.add({{"MeshRenderer", R"({"mesh":"bumpy.glb#mesh/a"})"}});
    const auto normals = [&] { return draw(p.s.extract(), kFront, {Buffer::normal}).images[0]; };
    auto image = normals();
    CHECK(near(pixel(image, 80, 128), {0.6f, 0, 0.8f}, 0.01f));
    CHECK(near(pixel(image, 180, 128), {0, 0.6f, 0.8f}, 0.01f));
    p.s.patch(id, "Transform", R"({"scale":[-1,1,1]})");  // now the parts have changed sides
    image = normals();
    CHECK(near(pixel(image, 180, 128), {-0.6f, 0, 0.8f}, 0.01f));
    CHECK(near(pixel(image, 80, 128), {0, 0.6f, 0.8f}, 0.01f));

    // A built-in mesh, with a texture that the entity names.
    Stage& s = p.s;
    s.patch(id, "MeshRenderer", R"({"visible":false})");
    p.file("right.png", plain(204, 128, 230));
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Material", R"({"normal_texture":"right.png"})"}});
    const Vec3 n = pixel(normals(), 128, 128);
    MESSAGE("on a box: ", n.x, " ", n.y, " ", n.z);
    CHECK(std::fabs(std::hypot(n.x, n.y) - 0.6f) < 0.01f);
    CHECK(n.z == doctest::Approx(0.8).epsilon(0.02));
}

// "bare:box" is asset:box without its tangents. Everything else comes from the project.
class Bare final : public render::MeshSource {
public:
    explicit Bare(render::MeshSource& project) : project_(project) {}
    std::shared_ptr<const render::Mesh> find_mesh(std::string_view name) override {
        if (name != "bare:box") return project_.find_mesh(name);
        if (!box_) {
            render::MeshData data = render::builtin_mesh("asset:box")->data();
            data.tangents.clear();
            box_ = ok(render::Mesh::create("bare:box", std::move(data)));
        }
        return box_;
    }
    render::SurfaceTexture find_texture(std::string_view name) override { return project_.find_texture(name); }
    std::shared_ptr<const assets::Model> find_model(std::uint64_t model) override { return project_.find_model(model); }

private:
    render::MeshSource& project_;
    std::shared_ptr<const render::Mesh> box_;
};

TEST_CASE("a normal map looks the same on a mesh that comes without tangents, also stretched and mirrored") {
    Project p;
    Bare source(p.source);
    p.s.extractor = render::Extractor(&source);
    p.file("aslant.png", plain(204, 166, 222));  // (0.6, 0.3, 0.74): to the right and a little up
    for (const std::string scale : {"[1.2,1.2,1.2]", "[2.2,0.7,1.2]", "[-1.2,1.6,0.8]"}) {
        std::array<std::vector<float>, 2> seen;
        for (std::size_t i = 0; i < 2; ++i) {
            const EntityId id = p.s.add({{"MeshRenderer", std::format(R"({{"mesh":"{}:box"}})", i == 0 ? "asset" : "bare")},
                                         {"Transform", std::format(R"({{"rotation":{{"deg":[25,35,10]}},"scale":{}}})", scale)}, {"Material", R"({"normal_texture":"aslant.png"})"}});
            seen[i] = draw(p.s.extract(), kFront, {Buffer::normal}).images[0].values;
            p.s.patch(id, "MeshRenderer", R"({"visible":false})");
        }
        REQUIRE(seen[0].size() == seen[1].size());
        float most = 0;
        for (std::size_t i = 0; i < seen[0].size(); ++i) most = std::max(most, std::fabs(seen[0][i] - seen[1][i]));
        MESSAGE("scale ", scale, ": normals differ by at most ", most);
        CHECK(most < 0.02f);
    }
}

TEST_CASE("light passes through the holes of a masked texture, with maps, rays and global illumination") {
    Project p;
    Gltf g;
    const auto holes = texture(g, quarters({{{200, 200, 200, 255}, {200, 200, 200, 0}, {200, 200, 200, 0}, {200, 200, 200, 255}}}));
    g.add("materials", json(std::format(R"({{"alphaMode":"MASK","alphaCutoff":0.5,"doubleSided":true,"pbrMetallicRoughness":{{"baseColorTexture":{{"index":{}}}}}}})", holes)));
    mesh(g, "a", square(g, -1, 1, 0));
    p.file("grid.glb", g.glb());
    Stage& s = p.s;
    s.add({{"DirectionalLight", R"({"lux":1000,"angular_diameter":0})"}});  // shines along -Z
    s.add({{"SkyLight", R"({"intensity":0})"}});
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,0,-2.5],"scale":[6,6,1]})"}, {"Material", R"({"base_color":[0.5,0.5,0.5],"roughness":1})"}});
    s.add({{"MeshRenderer", R"({"mesh":"grid.glb#mesh/a"})"}});
    const auto scene = s.extract();
    // From the side, to see the wall behind.
    const auto camera = look({0, 0, -0.2f}, {0, 0, -2}, 100);
    for (const auto shadows : {render::Shadows::maps, render::Shadows::rays}) {
        const auto direct = draw(scene, camera, {Buffer::direct}, [&](auto& q) { q.settings.shadows = shadows; }).images[0];
        const auto at = [&](double x, double y) { return pixel(direct, static_cast<std::uint32_t>(128 + x / 1.8 * 107.4), static_cast<std::uint32_t>(128 - y / 1.8 * 107.4)).x; };
        const float open = at(1.5, 0.5);
        CAPTURE(render::to_string(shadows));
        CHECK(open > 50);
        CHECK(at(-0.5, 0.5) == 0);
        CHECK(at(0.5, -0.5) == 0);
        CHECK(at(0.5, 0.5) == doctest::Approx(open).epsilon(0.05));
        CHECK(at(-0.5, -0.5) == doctest::Approx(open).epsilon(0.05));
    }
    const auto r = draw(scene, camera, {Buffer::direct, Buffer::indirect}, [](auto& q) { q.settings.mode = render::Mode::radiance; });
    CHECK(render::statistics(r.images[1]).channels[1].mean > 0.1);
}

TEST_CASE("materials and textures are there again after the renderer was trimmed") {
    Project p;
    p.file("red.png", plain(255, 0, 0));
    const EntityId box = p.s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Material", R"({"base_color":[1,0,0]})"}});
    for (const bool textured : {false, true}) {  // these come back in different ways
        if (textured) p.s.patch(box, "Material", R"({"base_color":[1,1,1],"base_color_texture":"red.png"})");
        const auto scene = p.s.extract();
        REQUIRE(scene->issues.empty());
        for (int i = 0; i < 2; ++i) {
            CAPTURE(textured);
            CAPTURE(i);
            CHECK(near(pixel(draw(scene, kFront, {Buffer::albedo}).images[0], 128, 128), {1, 0, 0}, 0.01f));
            renderer().trim();  // as the service does when nobody has asked for a while
        }
    }
}

TEST_CASE("the count of what is not finite finds a NaN and an infinity, in halves and in floats") {
    constexpr float kNan = std::numeric_limits<float>::quiet_NaN(), kInf = std::numeric_limits<float>::infinity();
    std::array<float, 16> floats{};  // two rows of two pixels
    floats[1] = kNan;
    floats[14] = -kInf;
    floats[4] = std::numeric_limits<float>::max();
    CHECK(render::count_not_finite(std::as_bytes(std::span(floats)), 2, 2, 32, 32) == 2);
    std::array<std::uint16_t, 24> halves{};  // two rows of two pixels, with room behind each that is not looked at
    halves[2] = 0x7e00;                      // NaN
    halves[13] = 0xfc00;                     // -infinity
    halves[4] = 0x7bff;                      // the largest number
    halves[8] = 0x7c00;                      // in the room behind
    CHECK(render::count_not_finite(std::as_bytes(std::span(halves)), 2, 2, 24, 16) == 2);
}

TEST_CASE("live pictures count what is not finite only if asked, and then in no pass of its own") {
    Project p;
    p.s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", "{}"}, {"Material", R"({"emissive_nits":1e9})"}});
    const auto scene = p.s.extract();
    struct Drawn { std::vector<std::string> passes; std::optional<std::uint64_t> not_finite; };
    const auto draw_one = [&](bool count) {
        const auto r = ok(renderer().live({.scene = scene, .camera = kFront, .width = 64, .height = 64, .ev100 = 0.0f, .cut = true, .read_back = true, .count_not_finite = count}));
        const auto rest = ok(renderer().finish_live());
        Drawn out;
        for (const rhi::PassTiming& t : ok(device().timings(r.done))) out.passes.push_back(t.name);
        REQUIRE(rest.pictures.size() == 1);
        out.not_finite = rest.pictures[0].not_finite;
        return out;
    };
    (void)draw_one(false);  // first use
    const Drawn off = draw_one(false), on = draw_one(true);
    CHECK_FALSE(off.not_finite.has_value());
    REQUIRE(on.not_finite.has_value());
    CHECK(*on.not_finite == 0);  // even this light: what is kept of a picture is cut off below what its numbers hold
    CHECK_FALSE(off.passes.empty());
    CHECK(off.passes == on.passes);
}

TEST_CASE("a live picture shows textures that arrive late as if they had always been there") {
    Project p;
    // More than one frame uploads, and different everywhere, so that nothing about it is small.
    constexpr int kSize = 2048;
    std::vector<std::uint8_t> texels(std::size_t{kSize} * kSize * 4, 255);
    for (std::size_t i = 0; i < texels.size(); i += 4) texels[i] = 200, texels[i + 1] = static_cast<std::uint8_t>(i / 4 * 2654435761u >> 27), texels[i + 2] = 10;
    for (int i = 0; i < 6; ++i) {
        texels[2] = static_cast<std::uint8_t>(i);  // or all of them would be one texture
        p.file(std::format("big{}.png", i), png(kSize, kSize, texels));
    }
    p.s.add({{"DirectionalLight", R"({"lux":50000})"}});
    for (int i = 0; i < 6; ++i)
        p.s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", std::format(R"({{"position":[{},{},0],"scale":[0.7,0.7,0.7]}})", (i % 3 - 1) * 0.8, i / 3 * 0.8 - 0.4)},
                 {"Material", std::format(R"({{"base_color_texture":"big{}.png"}})", i)}});
    const auto scene = p.s.extract();
    REQUIRE(scene->issues.empty());
    const auto picture = [&](bool first) { return render::LiveRequest{.scene = scene, .camera = kFront, .width = 256, .height = 256, .ev100 = 14.0f, .cut = first, .read_back = true}; };
    (void)ok(renderer().live(picture(true)));  // the first picture of a world waits for them
    renderer().trim();
    std::uint32_t restarts = 0, before = 0;
    std::vector<std::uint8_t> shown;
    const auto take = [&](const render::LiveResult& r) {
        for (const auto& q : r.pictures) {
            shown.resize(std::size_t{q.width} * q.height * 4);
            for (std::size_t y = 0; y < q.height; ++y) std::memcpy(&shown[y * q.width * 4], q.rgba.data() + y * q.pitch, std::size_t{q.width} * 4);
        }
    };
    int count = 0;
    for (bool settled = false; !settled && count < 600; ++count) {
        const auto r = ok(renderer().live(picture(count == 0)));
        if (count > 0 && r.still <= before) ++restarts;
        before = r.still;
        settled = r.settled;
        take(r);
    }
    take(ok(renderer().finish_live()));
    MESSAGE(count, " pictures until settled, values: restarts ", restarts);
    CHECK(count < 600);
    CHECK(restarts >= 1);  // otherwise this tests nothing
    const auto expected = draw(scene, kFront, {Buffer::final}, [](auto& q) { q.frames = 256; q.ev100 = 14.0f; }).images[0].bytes;
    REQUIRE(shown.size() == expected.size());
    double sum = 0;
    for (std::size_t i = 0; i < shown.size(); ++i) sum += std::abs(int{shown[i]} - int{expected[i]});
    MESSAGE("mean difference from the averaged picture, values: ", sum / static_cast<double>(shown.size()) * 4 / 3, " of 255");
    CHECK(sum / static_cast<double>(shown.size()) * 4 / 3 < 0.1);
}

TEST_CASE("textures are as detailed as in the native picture, however few pixels are drawn") {
    Project p;
    // Stripes of 2 texels on a slanted wall: which mip level shows them depends on the size of a pixel.
    constexpr int kSize = 512;
    std::vector<std::uint8_t> texels(std::size_t{kSize} * kSize * 4, 255);
    for (std::size_t i = 0; i < texels.size(); i += 4) texels[i] = texels[i + 1] = texels[i + 2] = (i / 4 % kSize / 2 + i / 4 / kSize / 2) % 2 == 0 ? 230 : 25;
    p.file("fine.png", png(kSize, kSize, texels));
    p.s.add({{"DirectionalLight", R"({"lux":50000})"}});
    p.s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"rotation":{"deg":[-50,0,0]},"scale":[2,2,0.1]})"}, {"Material", R"({"base_color_texture":"fine.png"})"}});
    const auto scene = p.s.extract();
    REQUIRE(scene->issues.empty());
    const auto at = [&](float scale) {
        return draw(scene, kFront, {Buffer::hdr}, [&](auto& q) { q.width = q.height = 512; q.frames = 256; q.ev100 = 14.0f; q.settings.resolution_scale = scale; }).images[0];
    };
    // How strong the stripes are: the spread of the values on the wall.
    const auto contrast = [](const render::Image& image) {
        double sum = 0, square = 0;
        int n = 0;
        for (std::uint32_t y = 160; y < 352; ++y)
            for (std::uint32_t x = 160; x < 352; ++x, ++n) {
                const double v = static_cast<double>(pixel(image, x, y).y);
                sum += v;
                square += v * v;
            }
        return std::sqrt(std::max(square / n - sum / n * sum / n, 0.0)) / (sum / n);
    };
    const double native = contrast(at(1)), two_thirds = contrast(at(2.0f / 3)), half = contrast(at(0.5f));
    MESSAGE("contrast of the stripes, values: native ", native, ", 2/3 ", two_thirds, ", 1/2 ", half);
    CHECK(native > 0.05);  // otherwise this tests nothing
    CHECK(relative(two_thirds, native) < 0.05);
    CHECK(relative(half, native) < 0.05);
}

TEST_CASE("light that bounces has the colour of the texture that it bounced off, and textures give light") {
    Project p;
    Stage& s = p.s;
    p.file("orange.png", plain(230, 120, 40));
    p.file("dull.png", plain(0, 255, 0));  // rough, not metallic
    const std::string color = std::format("[{:.6f},{:.6f},{:.6f}]", linear(230), linear(120), linear(40));
    const EntityId sun = s.add({{"DirectionalLight", R"({"lux":100000})"}, {"Transform", R"({"rotation":{"deg":[-90,0,0]}})"}});
    s.add({{"SkyLight", R"({"intensity":0})"}});
    const EntityId floor = s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,-0.5,0],"scale":[8,1,8]})"}, {"Material", "{}"}});
    // The sun does not reach the wall, since it shines straight down.
    s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,1.5,-2],"scale":[8,3,0.2]})"}, {"Material", R"({"base_color":[0.8,0.8,0.8],"roughness":1})"}});
    const auto wall = [&](const std::string& material) {
        s.patch(floor, "Material", material);
        const auto scene = s.extract();
        REQUIRE(scene->issues.empty());
        const auto r = draw(scene, look({0, 1.5f, 3}, {0, 1.5f, -2}, 25), {Buffer::indirect}, [](auto& q) {
            q.width = q.height = 128;
            q.settings.mode = render::Mode::radiance;
            q.frames_before = 128;
            q.frames = 128;
        });
        const Vec3 m = mean(r.images[0], 64, 64, 40);
        return std::array{static_cast<double>(m.x), static_cast<double>(m.y), static_cast<double>(m.z)};
    };
    for (const bool emits : {false, true}) {
        if (emits) s.patch(sun, "DirectionalLight", R"({"lux":0})");
        const char* rest = emits ? R"("base_color":[0,0,0],"roughness":1,"emissive_nits":3000)" : R"("roughness":1)";
        const char *name = emits ? "emissive_color" : "base_color", *texture = emits ? "emissive_texture" : "base_color_texture";
        const auto constant = wall(std::format(R"({{{},"{}":{}}})", rest, name, color));
        const auto textured = wall(std::format(R"({{{},"{}":[1,1,1],"{}":"orange.png","metallic_roughness_texture":"dull.png"}})", rest, name, texture));
        MESSAGE(std::string(emits ? "given" : "bounced"), " light, values: constant ", constant[0], " ", constant[1], " ", constant[2], ", texture ", textured[0], " ", textured[1], " ", textured[2]);
        CHECK(constant[0] > 10);
        CHECK(constant[0] > 2 * constant[1]);
        for (std::size_t c = 0; c < 3; ++c) CHECK(relative(textured[c], constant[c]) < 0.03);
        s.patch(floor, "Material", R"({"base_color_texture":"","emissive_texture":"","metallic_roughness_texture":""})");
    }
}

// A square of two by two quarters between -1 and 1, facing +Z: with vertex colours (linear), or all of a quarter's uvs in the
// middle of that quarter of a texture.
std::string quartered(Gltf& g, const std::array<std::array<float, 4>, 4>& colors, bool by_vertices, std::size_t material) {
    std::vector<float> p, n, uv, c;
    std::vector<std::uint16_t> indices;
    for (std::size_t q = 0; q < 4; ++q) {
        const float x = q % 2 == 0 ? -1.0f : 0.0f, y = q < 2 ? 1.0f : 0.0f;
        const auto base = static_cast<std::uint16_t>(q * 4);
        for (const auto& [dx, dy] : {std::pair{0.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, -1.0f}, {1.0f, -1.0f}}) {
            p.insert(p.end(), {x + dx, y + dy, 0});
            n.insert(n.end(), {0, 0, 1});
            uv.insert(uv.end(), {q % 2 == 0 ? 0.25f : 0.75f, q < 2 ? 0.25f : 0.75f});
            c.insert(c.end(), colors[q].begin(), colors[q].end());
        }
        for (const int i : {0, 2, 1, 1, 2, 3}) indices.push_back(static_cast<std::uint16_t>(base + i));
    }
    const auto position = g.accessor(p, "VEC3", 3);
    Json list = *g.doc.find("accessors");
    Json::Array changed = *list.as_array();
    changed[position].set("min", Json(Json::Array{-1, -1, 0})).set("max", Json(Json::Array{1, 1, 0}));
    g.doc.set("accessors", Json(std::move(changed)));
    const auto normal = g.accessor(n, "VEC3", 3), at = g.accessor(uv, "VEC2", 2), index = g.accessor(indices, "SCALAR", 1);
    const std::string color = by_vertices ? std::format(R"(,"COLOR_0":{})", g.accessor(c, "VEC4", 4)) : std::string{};
    return std::format(R"({{"attributes":{{"POSITION":{},"NORMAL":{},"TEXCOORD_0":{}{}}},"indices":{},"material":{}}})", position, normal, at, color, index, material);
}

TEST_CASE("vertex colours are drawn like a texture with the same colours, for the camera and for rays") {
    // The texture's values are sRGB; a vertex colour is linear, so it is what they decode to.
    constexpr std::array<std::array<std::uint8_t, 4>, 4> texels{{{230, 120, 40, 255}, {40, 120, 230, 255}, {188, 188, 188, 255}, {40, 200, 60, 0}}};
    std::array<std::array<float, 4>, 4> colors{};
    for (std::size_t q = 0; q < 4; ++q) colors[q] = {linear(texels[q][0]), linear(texels[q][1]), linear(texels[q][2]), static_cast<float>(texels[q][3]) / 255};
    for (const bool holes : {false, true}) {
        CAPTURE(holes);
        const auto picture = [&](bool by_vertices) {
            Project p;
            Gltf g;
            std::string texture_part;
            if (!by_vertices) texture_part = std::format(R"(,"baseColorTexture":{{"index":{}}})", texture(g, quarters(texels)));
            // Without holes the alpha mode is opaque, and the last quarter's alpha of 0 does not count.
            g.add("materials", json(std::format(R"({{"alphaMode":"{}","doubleSided":true,"pbrMetallicRoughness":{{"metallicFactor":0,"roughnessFactor":1{}}}}})", holes ? "MASK" : "OPAQUE", texture_part)));
            mesh(g, "panel", quartered(g, colors, by_vertices, 0));
            p.file("panel.glb", g.glb());
            p.s.add({{"MeshRenderer", R"({"mesh":"panel.glb#mesh/panel"})"}});
            p.s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,0,-1.5],"scale":[8,8,0.2]})"}, {"Material", R"({"base_color":[0.8,0.8,0.8],"roughness":1})"}});
            // A mirror beside what the camera sees of the panel, below it.
            p.s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,-1.6,0.5],"scale":[8,1,3]})"}, {"Material", R"({"base_color":[0.9,0.9,0.9],"metallic":1,"roughness":0.05})"}});
            p.s.add({{"DirectionalLight", R"({"lux":50000})"}, {"Transform", R"({"rotation":{"deg":[-30,0,0]}})"}});
            const auto scene = p.s.extract();
            REQUIRE(scene->issues.empty());
            std::vector<render::Image> out;
            const render::RenderCamera camera = look({0, 0.8f, 6}, {0, -0.3f, 0}, 40);
            for (const auto shadows : {render::Shadows::maps, render::Shadows::rays}) {
                auto r = draw(scene, camera, {Buffer::albedo, Buffer::direct}, [&](auto& q) { q.settings.shadows = shadows; });
                for (auto& image : r.images) out.push_back(std::move(image));
            }
            auto r = draw(scene, camera, {Buffer::hdr, Buffer::indirect}, [](auto& q) {
                q.settings.mode = render::Mode::radiance;
                q.frames_before = 96;
                q.frames = 64;
            });
            for (auto& image : r.images) out.push_back(std::move(image));
            return out;
        };
        const auto textured = picture(false), coloured = picture(true);
        REQUIRE(textured.size() == coloured.size());
        for (std::size_t image = 0; image < textured.size(); ++image)
            for (std::size_t c = 0; c < 3; ++c) {
                CAPTURE(image);
                CAPTURE(c);
                const auto x = render::statistics(textured[image]).channels[c], y = render::statistics(coloured[image]).channels[c];
                CHECK(y.mean == doctest::Approx(x.mean).epsilon(0.01));
            }
    }
}

TEST_CASE("a glTF material that is unlit is drawn as its colour, times texture and vertex colours, with holes where alpha says so") {
    constexpr std::array<std::array<std::uint8_t, 4>, 4> texels{{{230, 120, 40, 255}, {40, 120, 230, 255}, {188, 188, 188, 255}, {40, 200, 60, 0}}};
    Project p;
    Gltf g;
    const auto t = texture(g, quarters(texels));
    g.add("materials", json(std::format(R"({{"alphaMode":"MASK","pbrMetallicRoughness":{{"baseColorTexture":{{"index":{}}}}},"extensions":{{"KHR_materials_unlit":{{}}}}}})", t)));
    g.doc.set("extensionsUsed", json(R"(["KHR_materials_unlit"])"));
    mesh(g, "sign", quartered(g, {{{1, 1, 1, 1}, {1, 0.5f, 1, 1}, {1, 1, 1, 1}, {1, 1, 1, 1}}}, true, 0));
    p.file("sign.glb", g.glb());
    p.s.add({{"MeshRenderer", R"({"mesh":"sign.glb#mesh/sign"})"}});
    p.s.add({{"DirectionalLight", R"({"lux":50000})"}, {"Transform", R"({"rotation":{"deg":[-30,0,0]}})"}});
    const auto scene = p.s.extract();
    CHECK(scene->issues.empty());
    const auto image = draw(scene, kFront, {Buffer::final}, [](auto& q) { q.settings.vignette = 0, q.frames = 4; }).images[0];
    const auto off = [&](std::uint32_t x, std::uint32_t y, std::array<double, 3> color) {
        double out = 0;
        for (std::size_t c = 0; c < 3; ++c) out = std::max(out, std::fabs(image.bytes[(std::size_t{y} * 256 + x) * 4 + c] - color[c]));
        return out;
    };
    const double half = 255 * (1.055 * std::pow(static_cast<double>(linear(120)) / 2, 1 / 2.4) - 0.055);
    CHECK(off(80, 80, {230, 120, 40}) <= 1);
    CHECK(off(176, 80, {40, half, 230}) <= 1);
    CHECK(off(80, 176, {188, 188, 188}) <= 1);
    CHECK(off(176, 176, {40, 200, 60}) > 20);  // a hole
}

TEST_CASE("a vertex colour of one half is one half of the albedo, with the entity's own material too") {
    Project p;
    Gltf g;
    g.add("materials", json(R"({"pbrMetallicRoughness":{"metallicFactor":0}})"));
    mesh(g, "panel", quartered(g, {{{0.5f, 0.5f, 0.5f, 1}, {0.5f, 0.5f, 0.5f, 1}, {0.5f, 0.5f, 0.5f, 1}, {0.5f, 0.5f, 0.5f, 1}}}, true, 0));
    p.file("panel.glb", g.glb());
    const EntityId id = p.s.add({{"MeshRenderer", R"({"mesh":"panel.glb#mesh/panel"})"}});
    const auto albedo = [&] { return pixel(draw(p.s.extract(), kFront, {Buffer::albedo}).images[0], 100, 100); };
    const Vec3 of_model = albedo();
    p.s.patch(id, "Material", R"({"base_color":[1,0.5,1]})");
    const Vec3 own = albedo();
    // Its own material's base colour of 1 is multiplied by the mesh's colour.
    CHECK(own.x == doctest::Approx(0.5).epsilon(0.01));
    CHECK(own.y == doctest::Approx(0.25).epsilon(0.02));
    CHECK(of_model.x == doctest::Approx(0.5).epsilon(0.01));
}

TEST_CASE("two models that use the same image are drawn for rays as two with images of their own") {
    // The same picture to the eye; with "own" the second differs in an alpha that opaque surfaces do not read.
    const auto picture = [](bool own) {
        Project p;
        for (int m = 0; m < 2; ++m) {
            Gltf g;
            const std::uint8_t alpha = own && m == 1 ? 254 : 255;
            const auto t = texture(g, quarters({{{230, 120, 40, alpha}, {230, 120, 40, 255}, {40, 120, 230, 255}, {40, 120, 230, 255}}}));
            g.add("materials", json(std::format(R"({{"pbrMetallicRoughness":{{"metallicFactor":0,"baseColorTexture":{{"index":{}}}}}}})", t)));
            mesh(g, "tile", square(g, -1, 1, 0));
            p.file(std::format("tile{}.glb", m), g.glb());
            p.s.add({{"MeshRenderer", std::format(R"({{"mesh":"tile{}.glb#mesh/tile"}})", m)}, {"Transform", std::format(R"({{"position":[{},0,0]}})", m == 0 ? -1.05 : 1.05)}});
        }
        p.s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,-1.6,0.5],"scale":[8,1,3]})"}, {"Material", R"({"base_color":[0.8,0.8,0.8],"roughness":1})"}});
        p.s.add({{"DirectionalLight", R"({"lux":50000})"}, {"Transform", R"({"rotation":{"deg":[-45,0,0]}})"}});
        const auto scene = p.s.extract();
        REQUIRE(scene->issues.empty());
        return draw(scene, look({0, 0, 6}, {0, -0.3f, 0}, 40), {Buffer::albedo, Buffer::direct, Buffer::indirect}, [](auto& q) {
                   q.settings.mode = render::Mode::radiance;
                   q.frames_before = 64;
                   q.frames = 64;
               }).images;
    };
    const auto shared = picture(false), own = picture(true);
    REQUIRE(shared.size() == own.size());
    CHECK(render::statistics(shared[2]).channels[0].mean > 0.01);
    for (std::size_t image = 0; image < shared.size(); ++image)
        for (std::size_t c = 0; c < 3; ++c) {
            CAPTURE(image);
            CAPTURE(c);
            CHECK(render::statistics(shared[image]).channels[c].mean == doctest::Approx(render::statistics(own[image]).channels[c].mean).epsilon(0.01));
        }
}

TEST_CASE("textures repeat, mirror and end separately across and down, for the camera and for rays") {
    constexpr int kRepeat = 10497, kMirror = 33648, kClamp = 33071;
    struct Case { int u, v; bool right, bottom; };  // which quarter shows at (1.25, 1.25)
    for (const Case c : {Case{kClamp, kRepeat, true, false}, Case{kRepeat, kClamp, false, true}, Case{kMirror, kRepeat, true, false}, Case{kRepeat, kMirror, false, true}}) {
        CAPTURE(c.u);
        CAPTURE(c.v);
        Project p;
        Gltf g;
        g.add("samplers", json(std::format(R"({{"magFilter":9728,"minFilter":9728,"wrapS":{},"wrapT":{}}})", c.u, c.v)));
        // Opaque only in the quarter that is expected, so that rays pass if they look elsewhere.
        std::array<std::array<std::uint8_t, 4>, 4> colors{{{255, 0, 0, 0}, {0, 255, 0, 0}, {0, 0, 255, 0}, {255, 255, 255, 0}}};
        const std::size_t expected = (c.bottom ? 2 : 0) + (c.right ? 1 : 0);
        colors[expected][3] = 255;
        const auto t = texture(g, quarters(colors));
        g.add("materials", json(std::format(R"({{"alphaMode":"MASK","doubleSided":true,"pbrMetallicRoughness":{{"metallicFactor":0,"baseColorTexture":{{"index":{},"extensions":{{"KHR_texture_transform":{{"scale":[2,2]}}}}}}}}}})", t)));
        g.add("extensionsUsed", Json("KHR_texture_transform"));
        mesh(g, "cloth", square(g, -1, 1, 0));
        p.file("cloth.glb", g.glb());
        p.s.add({{"MeshRenderer", R"({"mesh":"cloth.glb#mesh/cloth"})"}});
        p.s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", R"({"position":[0,0,-1.1],"scale":[8,8,0.2]})"}, {"Material", R"({"base_color":[0.8,0.8,0.8]})"}});
        p.s.add({{"DirectionalLight", R"({"lux":100000,"angular_diameter":{"deg":0}})"}});  // at the horizon, so little of it arrives
        const auto scene = p.s.extract();
        REQUIRE(scene->issues.empty());
        const auto albedo = draw(scene, kFront, {Buffer::albedo}).images[0];
        const Vec3 color{colors[expected][0] / 255.0f, colors[expected][1] / 255.0f, colors[expected][2] / 255.0f};
        // The texture runs from 0 to 2 over the square: this is at (1.25, 1.25).
        CHECK(near(pixel(albedo, static_cast<std::uint32_t>(128 + 0.25 * 256 / 2.68), static_cast<std::uint32_t>(128 + 0.25 * 256 / 2.68)), color, 0.01f));
        // The shadow on the wall behind, seen from between the two. The sun shines along -z.
        for (const auto shadows : {render::Shadows::maps, render::Shadows::rays}) {
            CAPTURE(render::to_string(shadows));
            const auto direct = draw(scene, look({0, 0, -0.1f}, {0, 0, -2}, 100), {Buffer::direct}, [&](auto& q) { q.settings.shadows = shadows; }).images[0];
            const auto at = [&](double x, double y) { return pixel(direct, static_cast<std::uint32_t>(128 + x / 0.9 * 107.4), static_cast<std::uint32_t>(128 - y / 0.9 * 107.4)).x; };
            const float open = at(1.05, 0);
            CHECK(open > 1);
            CHECK(at(0.25, -0.25) == 0);
        }
    }
}

TEST_CASE("each texture of a material is placed by its own transform") {
    Project p;
    Gltf g;
    const auto colors = texture(g, quarters({{{255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 255, 255}}}));
    const auto roughness = texture(g, quarters({{{0, 51, 0, 255}, {0, 102, 0, 255}, {0, 153, 0, 255}, {0, 204, 0, 255}}}));
    const auto glow = texture(g, quarters({{{255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 255, 255}}}));
    const auto placed = [](std::size_t index, std::string_view transform) { return std::format(R"({{"index":{}{}}})", index, transform.empty() ? std::string() : std::format(R"(,"extensions":{{"KHR_texture_transform":{}}})", transform)); };
    // As it is, half a texture to the right, and half a texture down.
    const auto material = [&](std::string_view base, std::string_view rough, std::string_view emissive) {
        return json(std::format(R"({{"pbrMetallicRoughness":{{"baseColorTexture":{},"metallicRoughnessTexture":{},"metallicFactor":0}},"emissiveTexture":{},"emissiveFactor":[1,1,1]}})",
                                placed(colors, base), placed(roughness, rough), placed(glow, emissive)));
    };
    g.add("materials", material("", R"({"offset":[0.5,0]})", R"({"offset":[0,0.5]})"));
    g.add("materials", material(R"({"offset":[0.5,0]})", R"({"offset":[0.5,0]})", R"({"offset":[0.5,0]})"));
    g.add("materials", json(std::format(R"({{"pbrMetallicRoughness":{{"baseColorTexture":{{"index":{},"texCoord":1}}}}}})", colors)));
    g.add("extensionsUsed", Json("KHR_texture_transform"));
    mesh(g, "own", square(g, -1, 1, 0));
    mesh(g, "same", square(g, -1, 1, 1));
    mesh(g, "second", square(g, -1, 1, 2));
    p.file("placed.glb", g.glb());
    const EntityId id = p.s.add({{"MeshRenderer", R"({"mesh":"placed.glb#mesh/own"})"}});
    auto scene = p.s.extract();
    REQUIRE(scene->issues.size() == 1);  // rays can only place all alike
    CHECK(scene->issues[0].message.contains("KHR_texture_transform"));
    const auto r = draw(scene, kFront, {Buffer::albedo, Buffer::roughness, Buffer::emissive});
    const auto top_left = [&](std::size_t image) { return pixel(r.images[image], 128 - 48, 128 - 48); };
    CHECK(near(top_left(0), {1, 0, 0}, 0.01f));
    CHECK(top_left(1).x == doctest::Approx(0.4).epsilon(0.02));
    const Vec3 emitted = top_left(2);
    CHECK(emitted.z > 0);
    CHECK(emitted.x == 0);
    CHECK(emitted.y == 0);

    p.s.patch(id, "MeshRenderer", R"({"mesh":"placed.glb#mesh/same"})");
    scene = p.s.extract();
    CHECK(scene->issues.empty());
    CHECK(near(pixel(draw(scene, kFront, {Buffer::albedo}).images[0], 128 - 48, 128 - 48), {0, 1, 0}, 0.01f));

    p.s.patch(id, "MeshRenderer", R"({"mesh":"placed.glb#mesh/second"})");
    scene = p.s.extract();
    REQUIRE(scene->issues.size() == 1);
    CHECK(scene->issues[0].message.contains("second set of UVs"));
}

TEST_CASE("the first picture of a world has all of its textures, and those that come later bring the exposure that belongs to them") {
    // Surfaces are white until their textures are there, and these are dark.
    for (const auto mode : {render::Mode::fast, render::Mode::radiance}) {
        for (const bool late : {false, true}) {
            Project p;
            const auto fill = [&](const auto& put) {
                for (int i = 0; i < 6; ++i) put(std::format("dark{}.png", i), plain(40, 40, static_cast<std::uint8_t>(40 + i)));
            };
            if (late) fill([&](const std::string& name, const std::string& bytes) { p.dir.write(name, bytes), ok(p.db->request_import(name)); });
            else fill([&](const std::string& name, const std::string& bytes) { p.file(name, bytes); });
            p.s.add({{"PointLight", R"({"lumens":3000})"}, {"Transform", R"({"position":[0,0,4]})"}});
            for (int i = 0; i < 6; ++i)
                p.s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Transform", std::format(R"({{"position":[{},{},0],"scale":[1.5,1.5,0.1]}})", (i % 3 - 1) * 1.5, i / 3 * 1.5 - 0.75)},
                         {"Material", std::format(R"({{"base_color_texture":"dark{}.png","roughness":1}})", i)}});
            auto scene = p.s.extract();
            CHECK(scene->awaits == late);
            std::vector<float> ev100;
            std::vector<bool> whole;
            constexpr std::size_t kCount = 160, kArrive = 10;
            for (std::size_t i = 0; i < kCount; ++i) {
                if (late && i == kArrive) {
                    p.db->wait_idle();
                    p.db->apply_completed();
                    scene = p.s.extract();
                    CHECK_FALSE(scene->awaits);
                }
                const auto r = ok(renderer().live({.scene = scene, .camera = kFront, .width = 256, .height = 256, .settings = {.mode = mode}}));
                ev100.push_back(r.ev100);
                whole.push_back(r.whole);
            }
            (void)ok(renderer().finish_live());
            const std::size_t first = static_cast<std::size_t>(std::ranges::find(whole, true) - whole.begin());
            REQUIRE(first < kCount);
            MESSAGE(std::string(render::to_string(mode)), std::string(late ? ", loaded later" : ""), ": EV100 ", ev100[0], ", whole at picture ", first, " with ", ev100[first], ", 30 later ", ev100[first + 30], ", at last ", ev100.back());
            CHECK(late == (first >= kArrive));
            CHECK(first < kArrive + 20);
            if (late) CHECK(ev100[0] > ev100.back() + 1);  // or this tests nothing
            for (std::size_t i = first; i < kCount; ++i) CHECK(std::fabs(ev100[i] - ev100.back()) < 0.1f);
        }
    }
}

TEST_CASE("a world awaits the models and textures that it named when it was new, and nothing that it names later") {
    Project p;
    Gltf g;
    const auto red = g.add("materials", json(R"({"name":"red","pbrMetallicRoughness":{"baseColorFactor":[1,0,0,1]}})"));
    mesh(g, "panel", square(g, -1, 1, red));
    const auto arrives = [&] {
        p.db->wait_idle();
        p.db->apply_completed();
    };
    for (const std::string name : {"first", "second"}) p.dir.write(name + ".glb", g.glb());
    p.dir.write("paint.png", plain(200, 30, 30));
    p.dir.write("later.png", plain(30, 30, 200));
    p.s.add({{"MeshRenderer", R"({"mesh":"first.glb#mesh/panel"})"}});
    p.s.add({{"MeshRenderer", R"({"mesh":"nowhere.glb#mesh/panel"})"}});  // nobody loads this one
    p.s.add({{"MeshRenderer", R"({"mesh":"asset:box"})"}, {"Material", R"({"base_color_texture":"paint.png"})"}});
    ok(p.db->request_import("first.glb"));
    CHECK(p.s.extract()->awaits);
    arrives();
    CHECK_FALSE(p.s.extract()->awaits);

    ok(p.db->request_import("second.glb"));
    p.s.add({{"MeshRenderer", R"({"mesh":"second.glb#mesh/panel"})"}});
    CHECK_FALSE(p.s.extract()->awaits);
    arrives();

    p.s.extractor.replace();  // another world, which names a texture that is on its way
    ok(p.db->request_import("paint.png"));
    CHECK(p.s.extract()->awaits);
    arrives();
    CHECK_FALSE(p.s.extract()->awaits);
}

// AETHER_MODELS=directory render_tests -ns -tc="measure: models"
TEST_CASE("measure: models" * doctest::skip()) {
    const char* folder = std::getenv("AETHER_MODELS");
    REQUIRE(folder != nullptr);
    const auto megabytes = [](std::uint64_t bytes) { return static_cast<double>(bytes) / 1048576; };
    const auto memory = [&](std::string_view when) {
        const auto m = device().memory();
        std::string text = std::format("  MB {}: total {:.1f}", when, megabytes(m.total));
        for (std::size_t i = 0; i < m.categories.size(); ++i)
            if (m.categories[i].bytes != 0) text += std::format(", {} {:.1f}", rhi::to_string(static_cast<rhi::MemoryCategory>(i)), megabytes(m.categories[i].bytes));
        MESSAGE(text);
    };
    for (const std::string name : {"", "DamagedHelmet.glb", "FlightHelmet/FlightHelmet.gltf", "Lantern.glb"}) {
        Project p(assets::TextureCompression::fast);
        std::filesystem::copy(folder, p.dir.path, std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing);
        p.s.add({{"DirectionalLight", R"({"lux":100000})"}, {"Transform", R"({"rotation":{"deg":[-40,30,0]}})"}});
        if (name.empty()) {
            p.s.add({{"MeshRenderer", R"({"mesh":"asset:sphere"})"}});
        } else {
            const auto handle = ok(p.db->import_now(name));
            while (p.db->encoding() != 0) {
                p.db->wait_idle();
                p.db->apply_completed();
            }
            ok(assets::instantiate(p.s.world, *p.db->model(handle), name, "model"));
        }
        const auto scene = p.s.extract();
        for (const auto& issue : scene->issues) MESSAGE("issue: ", issue.message);
        std::optional<render::Bounds> all;
        for (const auto& i : scene->instances) all = all ? merge(*all, i.bounds) : i.bounds;
        MESSAGE((name.empty() ? "a sphere" : name), ", ", scene->instances.size(), " instances");
        for (const auto mode : {render::Mode::fast, render::Mode::radiance}) {
            (void)ok(renderer().finish_live());
            renderer().trim();
            std::vector<double> wall, gpu;
            auto last = std::chrono::steady_clock::now();
            constexpr int kBefore = 120, kCounted = 400;
            for (int i = 0; i < kBefore + kCounted; ++i) {
                const float a = 0.35f + static_cast<float>(i) * 0.004f;
                const auto r = ok(renderer().live({.scene = scene, .camera = render::frame(*all, {std::sin(a), 0.25f, std::cos(a)}, 0.7f, 16.0f / 9), .width = 1920, .height = 1080, .ev100 = 14.0f, .settings = {.mode = mode}, .cut = i == 0}));
                const auto now = std::chrono::steady_clock::now();
                if (i >= kBefore) {
                    wall.push_back(std::chrono::duration<double, std::milli>(now - last).count());
                    gpu.insert(gpu.end(), r.gpu_ms.begin(), r.gpu_ms.end());
                }
                last = now;
            }
            double sum = 0;
            for (const double v : wall) sum += v;
            std::ranges::sort(wall);
            std::ranges::sort(gpu);
            MESSAGE("  ", render::to_string(mode), " 1920x1080 native, turning, no display: wall clock ms per frame mean ", sum / static_cast<double>(wall.size()), " median ", wall[wall.size() / 2], " p99 ", wall[wall.size() * 99 / 100], "; gpu median ", gpu[gpu.size() / 2]);
            memory(render::to_string(mode));
        }
        (void)ok(renderer().finish_live());
        renderer().trim();
    }
}
