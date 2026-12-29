// engine/asset_gpu on the real device.

#include <cmath>
#include <memory>
#include <set>

#include "aether/asset_gpu/mesh_source.h"
#include "aether/assets/texture.h"
#include "aether/shader/compiler.h"
#include "gltf_builder.h"
#include "gpu_readback.h"

using namespace aether;
using namespace aether::assets;
using test::json;
using test::ok;

namespace {

std::string model_file(int quads, std::uint8_t shade, int size = 64) {
    test::Gltf g;
    std::vector<std::uint8_t> pixels;
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            pixels.insert(pixels.end(), {shade, static_cast<std::uint8_t>(x * 255 / size), static_cast<std::uint8_t>(y * 255 / size), 255});
        }
    }
    Json image = Json::make_object();
    image.set("uri", "data:image/png;base64," + test::base64(test::png(size, size, pixels)));
    g.add("images", image);
    g.add("textures", json(R"({"source":0})"));
    g.add("materials", json(R"({"name":"skin","alphaMode":"MASK","pbrMetallicRoughness":{"baseColorTexture":{"index":0}},
        "normalTexture":{"index":0},"emissiveFactor":[1,1,1],"emissiveTexture":{"index":0}})"));
    test::add_grid(g, test::grid(quads), 0);
    return g.glb();
}

struct Fixture {
    test::TempDir dir;
    JobSystem jobs{2};
    std::unique_ptr<AssetDatabase> db;
    rhi::Device device;
    explicit Fixture(const rhi::DeviceDesc& desc = {}) : device(ok(rhi::Device::create(desc))) {
        db = ok(AssetDatabase::open({.root = dir.path, .cache_dir = {}}, jobs));
    }
    AssetHandle import(const std::string& name, const std::string& file) {
        dir.write(name, file);
        const AssetHandle h = ok(db->import_now(name));
        db->wait_idle();
        db->apply_completed();
        return h;
    }
    void expect_equal(const asset_gpu::AssetGpu& gpu, AssetHandle h) {
        test::Readback read{device};
        std::size_t vertices = 0, mips = 0;
        CHECK(read.differences(gpu.model(h), *db->model(h), &vertices, &mips) == "");
        CHECK(vertices > 0);
        CHECK(mips > 0);
    }
};

// How many textures of different content a model has: what the GPU holds, however many of its materials' uses share one.
std::size_t unique_textures(const Model& model) {
    std::set<std::string> hashes;
    for (const TextureData& t : model.textures) hashes.insert(t.content_hash);
    return hashes.size();
}

}  // namespace

TEST_CASE("a model is uploaded within the frame allowance and reads back bit for bit") {
    Fixture f;
    const AssetHandle h = f.import("a.glb", model_file(200, 40, 256));
    REQUIRE(f.db->model(h)->textures[0].format == TextureFormat::bc7);
    auto gpu = ok(asset_gpu::AssetGpu::create(f.device, {.upload_bytes_per_frame = 256 << 10}));
    CHECK(gpu->model(h).placeholder);

    auto list = ok(f.device.begin_commands());
    ok(gpu->update(list, asset_gpu::resolve(*f.db, {{h}})));
    CHECK(gpu->model(h).placeholder);  // not all there yet
    CHECK(gpu->stats().pending_bytes > 0);
    CHECK(gpu->stats().uploaded_bytes <= 256 << 10);
    test::Readback{f.device}.finish(std::move(list));

    std::uint64_t most = 0;
    CHECK(test::upload(*gpu, *f.db, f.device, {{h}}, &most) > 2);
    CHECK(most <= 256 << 10);
    const asset_gpu::Model& model = gpu->model(h);
    CHECK_FALSE(model.placeholder);
    CHECK(model.material_count == 2);
    CHECK(model.textures[0].format == rhi::Format::bc7_srgb);
    CHECK(model.meshes[0].submeshes[0].material == 0);
    CHECK(model.meshes[0].ray->indices.size() / 3 == f.db->model(h)->meshes[0].triangles());
    CHECK(model.meshes[0].ray->positions.size() <= model.meshes[0].vertex_count);
    f.expect_equal(*gpu, h);

    test::Readback read{f.device};
    const auto records = read.buffer(model.materials, sizeof(asset_gpu::GpuMaterial) * 2);
    asset_gpu::GpuMaterial first;
    std::memcpy(&first, records.data(), sizeof(first));
    CHECK(first.base_color_texture == model.textures[0].descriptor);
    CHECK(first.emissive[0] == 1000);
    CHECK(first.emissive[3] == 0.5f);
    CHECK((first.flags & asset_gpu::kMasked) != 0);
    CHECK((first.flags & asset_gpu::kMetallicRoughnessTexture) == 0);
}

TEST_CASE("a placeholder stands in, the budget evicts and refuses, and a reload swaps without freeing early") {
    Fixture f;
    const AssetHandle a = f.import("a.glb", model_file(8, 10)), b = f.import("b.glb", model_file(8, 200));
    auto probe = ok(asset_gpu::AssetGpu::create(f.device, {}));
    CHECK(test::upload(*probe, *f.db, f.device, {{a}}) == 1);
    const std::uint64_t one = probe->model(a).bytes, base = probe->placeholder().bytes;

    auto small = ok(asset_gpu::AssetGpu::create(f.device, {.max_bytes = base + one + one / 2}));
    CHECK(test::upload(*small, *f.db, f.device, {{a, b}}) == 1);
    CHECK_FALSE(small->model(a).placeholder);
    CHECK(small->model(b).placeholder);
    CHECK(small->stats().over_budget == 1);
    CHECK(small->stats().problems.size() == 1);
    CHECK(small->stats().resident_bytes <= base + one + one / 2);
    CHECK(test::upload(*small, *f.db, f.device, {{b}}) == 1);  // a is no longer wanted and makes room
    CHECK(small->model(a).placeholder);
    CHECK_FALSE(small->model(b).placeholder);

    // Reload: new texels, same geometry.
    const rhi::BufferHandle positions = probe->model(a).meshes[0].positions;
    const asset_gpu::Texture old = probe->model(a).textures[0];
    const std::uint64_t rt_version = probe->model(a).meshes[0].rt_version;
    auto in_flight = ok(f.device.begin_commands());  // begun while the old texture is current
    auto held = ok(f.device.create_buffer({.size = 1 << 16, .memory = rhi::MemoryType::readback}));
    in_flight.barrier(old.handle, asset_gpu::kTextureUses, rhi::Use::copy_read, 0, 1);
    in_flight.copy_texture_to_buffer(old.handle, 0, 0, held.get(), 0);
    f.import("a.glb", model_file(8, 240));
    CHECK(test::upload(*probe, *f.db, f.device, {{a}}) == 1);
    test::Readback{f.device}.finish(std::move(in_flight));  // still valid
    CHECK(probe->model(a).meshes[0].positions == positions);
    CHECK(probe->model(a).meshes[0].rt_version == rt_version);
    CHECK(probe->model(a).textures[0].handle != old.handle);
    f.expect_equal(*probe, a);

    // A model that is gone is let go.
    std::filesystem::remove(f.dir.path / "a.glb");
    f.db->forget_deleted();
    CHECK(test::upload(*probe, *f.db, f.device, {{a}}) == 1);
    CHECK(probe->model(a).placeholder);
    CHECK(probe->stats().resident_bytes == base);
}

TEST_CASE("without BC the textures are decoded to RGBA8") {
    Fixture f({.disable = {rhi::Capability::bc_textures}});
    const AssetHandle h = f.import("a.glb", model_file(4, 90));
    auto gpu = ok(asset_gpu::AssetGpu::create(f.device, {}));
    CHECK(test::upload(*gpu, *f.db, f.device, {{h}}) >= 1);
    const asset_gpu::Model& model = gpu->model(h);
    REQUIRE_FALSE(model.placeholder);
    CHECK(model.textures[0].format == rhi::Format::rgba8_srgb);
    CHECK(gpu->stats().decoded_textures == unique_textures(*f.db->model(h)));
    const TextureData& source = f.db->model(h)->textures[0];
    const auto texels = test::Readback{f.device}.texture(model.textures[0], 0);
    REQUIRE(texels.size() == 64 * 64 * 4);
    const auto expected = read_texel(source, 0, 17, 33);
    CHECK(std::memcmp(&texels[(33 * 64 + 17) * 4], expected.data(), 4) == 0);
}

TEST_CASE("the ray scene takes the proxies and shares a BC texture and an RGBA8 one") {
    Fixture f;
    const AssetHandle bc = f.import("a.glb", model_file(8, 10)), plain = f.import("b.glb", model_file(8, 20, 30));
    REQUIRE(f.db->model(plain)->textures[0].format == TextureFormat::rgba8);
    auto gpu = ok(asset_gpu::AssetGpu::create(f.device, {}));
    CHECK(test::upload(*gpu, *f.db, f.device, {{bc, plain}}) == 1);

    std::vector<radiance::RtMesh> meshes;
    std::vector<radiance::RtTexture> textures;
    std::vector<radiance::RtMaterial> materials;
    gpu->append_rt(meshes, textures, materials);
    REQUIRE(meshes.size() == 3);  // the placeholder's first
    CHECK(textures.size() == 1 + unique_textures(*f.db->model(bc)) + unique_textures(*f.db->model(plain)));
    CHECK(materials.size() == 6);
    for (const auto& m : meshes) CHECK((m.id & asset_gpu::kRtIdBase) != 0);
    std::vector<radiance::RtInstance> instances;
    for (const AssetHandle h : {bc, plain}) {
        const asset_gpu::Mesh& m = gpu->model(h).meshes[0];
        instances.push_back({.id = h.value, .mesh = m.rt_id, .materials = m.rt_materials});
    }
    auto rt = ok(radiance::RtScene::create(f.device));
    auto list = ok(f.device.begin_commands());
    const auto frame = rt.update(list, {.meshes = meshes, .textures = textures, .materials = materials, .instances = instances});
    REQUIRE_MESSAGE(frame.has_value(), (frame ? std::string() : frame.error().front().path + ": " + frame.error().front().message));
    CHECK(frame->stats.textures >= 2);
    CHECK(frame->stats.built == 2);  // nothing places the placeholder
    test::Readback{f.device}.finish(std::move(list));
}

namespace {

// A masked material whose textures all vary or differ, so that a wrong one shows.
std::string traced_file() {
    test::Gltf g;
    std::vector<std::uint8_t> colour, surface, glow;
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            colour.insert(colour.end(), {static_cast<std::uint8_t>(x * 4), static_cast<std::uint8_t>(y * 4), 200,
                                         static_cast<std::uint8_t>(x < 32 ? 0 : 255)});
            surface.insert(surface.end(), {255, 128, 64, 255});
            glow.insert(glow.end(), {40, static_cast<std::uint8_t>(y * 4), static_cast<std::uint8_t>(x * 4), 255});
        }
    }
    for (const auto* pixels : {&colour, &surface, &glow}) {
        Json image = Json::make_object();
        image.set("uri", "data:image/png;base64," + test::base64(test::png(64, 64, *pixels)));
        g.add("images", image);
    }
    for (int i = 0; i < 3; ++i) g.add("textures", json(R"({"source":)" + std::to_string(i) + "}"));
    g.add("materials", json(R"({"alphaMode":"MASK","emissiveFactor":[1,1,1],"emissiveTexture":{"index":2},
        "pbrMetallicRoughness":{"baseColorTexture":{"index":0},"metallicRoughnessTexture":{"index":1}}})"));
    test::add_grid(g, test::grid(8, 0.0f), 0);
    return g.glb();
}

float linear(std::uint8_t encoded) {
    const float c = static_cast<float>(encoded) / 255.0f;
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

// Of tests/radiance/reference/shaders/probe.slang.
struct Ray {
    Vec3 origin;
    float t_min = 0;
    Vec3 direction;
    float t_max = 1e6f;
};
struct Found {
    std::array<float, 4> position, previous, geometric, normal, base_color, emissive;
    std::array<float, 2> uv;
    float metallic;
    std::uint32_t instance, geometry, primitive, any, opaque_primitive;
};

}  // namespace

TEST_CASE("rays read the shared textures and pass where the mask is clear") {
    Fixture f;
    const AssetHandle h = f.import("t.glb", traced_file());
    const auto texture_asset = f.db->find("t.glb#texture/image0");
    auto gpu = ok(asset_gpu::AssetGpu::create(f.device, {}));
    std::vector<AssetHandle> wanted{h};
    if (texture_asset) wanted.push_back(*texture_asset);
    CHECK(test::upload(*gpu, *f.db, f.device, wanted) >= 1);
    REQUIRE(texture_asset);
    REQUIRE(gpu->texture(*texture_asset) != nullptr);
    CHECK(gpu->texture(*texture_asset)->descriptor == gpu->model(h).textures[0].descriptor);

    std::vector<radiance::RtMesh> meshes;
    std::vector<radiance::RtTexture> textures;
    std::vector<radiance::RtMaterial> materials;
    gpu->append_rt(meshes, textures, materials);
    CHECK(std::ranges::find(textures, gpu->texture(*texture_asset)->rt_id, &radiance::RtTexture::id) != textures.end());
    const asset_gpu::Mesh& mesh = gpu->model(h).meshes[0];
    const std::vector<radiance::RtInstance> instances{{.id = 1, .mesh = mesh.rt_id, .materials = mesh.rt_materials}};
    auto rt = ok(radiance::RtScene::create(f.device));
    test::Readback queue{f.device};
    {
        auto list = ok(f.device.begin_commands());
        ok(rt.update(list, {.meshes = meshes, .textures = textures, .materials = materials, .instances = instances}));
        queue.finish(std::move(list));
    }

    shader::Compiler compiler;
    const std::filesystem::path root = std::filesystem::path(AETHER_SOURCE_DIR);
    const auto compiled = compiler.compile({.source = root / "tests/radiance/reference/shaders/probe.slang",
                                            .include_dirs = {root / "shaders", root / "shaders/radiance/rt_scene"}});
    REQUIRE(compiled.program.has_value());
    auto pipeline = ok(f.device.create_compute_pipeline(*compiled.program, {.entry = "probe", .intersection = rt.intersection()}));

    // Towards texel centres of the grid, which spans x, y in [0, 1] with uv (x, 1 - y).
    std::vector<Ray> rays;
    std::vector<std::array<std::uint32_t, 2>> texels;
    for (std::uint32_t ty = 3; ty < 64; ty += 6) {
        for (std::uint32_t tx = 3; tx < 64; tx += 6) {
            rays.push_back({.origin = {(static_cast<float>(tx) + 0.5f) / 64, 1 - (static_cast<float>(ty) + 0.5f) / 64, 2},
                            .direction = {0, 0, -1}});
            texels.push_back({tx, ty});
        }
    }
    auto in = ok(f.device.create_buffer({.size = rays.size() * sizeof(Ray), .memory = rhi::MemoryType::upload}));
    std::memcpy(ok(f.device.map(in.get())).data(), rays.data(), rays.size() * sizeof(Ray));
    auto out = ok(f.device.create_buffer({.size = rays.size() * sizeof(Found)}));  // shaders cannot write readback memory
    struct {
        radiance::RtSceneView scene;
        rhi::Descriptor rays, found;
        std::uint32_t count;
        float cone_width;
        std::array<std::uint32_t, 2> pad{};
    } block{ok(rt.view(pipeline.get())), ok(f.device.buffer_descriptor(in.get())), ok(f.device.buffer_descriptor(out.get())),
            static_cast<std::uint32_t>(rays.size()), 0};
    {
        auto list = ok(f.device.begin_commands());
        list.bind_pipeline(pipeline.get());
        list.bind_block(0, block);
        list.dispatch((block.count + 63) / 64);
        list.barrier(rhi::Use::compute_write, rhi::Use::copy_read);
        queue.finish(std::move(list));
    }
    std::vector<Found> found(rays.size());
    std::memcpy(found.data(), queue.buffer(out.get(), found.size() * sizeof(Found)).data(), found.size() * sizeof(Found));

    const auto model = f.db->model(h);
    const auto& m = model->materials[0];
    const TextureData& colour = model->textures[static_cast<std::size_t>(m.base_color_texture.texture)];
    const TextureData& glow = model->textures[static_cast<std::size_t>(m.emissive_texture.texture)];
    REQUIRE(colour.format == TextureFormat::bc7);
    std::size_t hits = 0, passed = 0;
    float worst = 0;
    for (std::size_t i = 0; i < rays.size(); ++i) {
        const auto [tx, ty] = texels[i];
        const Found& r = found[i];
        if (tx < 32) {  // masked away
            CHECK(r.position[3] < 0);
            passed += r.position[3] < 0;
            continue;
        }
        REQUIRE(r.position[3] >= 0);
        ++hits;
        const auto c = read_texel(colour, 0, tx, ty), e = read_texel(glow, 0, tx, ty);
        for (std::size_t k = 0; k < 3; ++k) {
            worst = std::max(worst, std::abs(r.base_color[k] - linear(c[k])));
            worst = std::max(worst, std::abs(r.emissive[k] / 1000 - linear(e[k])));
        }
        worst = std::max({worst, std::abs(r.emissive[3] - 128 / 255.0f), std::abs(r.metallic - 64 / 255.0f)});
    }
    MESSAGE(hits, " hits, ", passed, " passed the mask, largest difference ", worst);
    CHECK(hits > 30);
    CHECK(passed > 30);
    CHECK(worst < 0.02f);
}

TEST_CASE("without geometry only the textures are uploaded and offered") {
    Fixture f;
    const AssetHandle h = f.import("a.glb", model_file(64, 10));
    auto gpu = ok(asset_gpu::AssetGpu::create(f.device, {.geometry = false}));
    CHECK(test::upload(*gpu, *f.db, f.device, {{h}}) == 1);
    const asset_gpu::Model& model = gpu->model(h);
    REQUIRE_FALSE(model.placeholder);
    CHECK(model.meshes.empty());
    CHECK(model.material_count == 0);
    REQUIRE(model.textures.size() == f.db->model(h)->textures.size());
    CHECK(model.textures[0].rt_version != 0);
    std::vector<radiance::RtMesh> meshes;
    std::vector<radiance::RtTexture> textures;
    std::vector<radiance::RtMaterial> materials;
    gpu->append_rt(meshes, textures, materials);
    CHECK(meshes.empty());
    CHECK(materials.empty());
    // The base colour and the emission are the same content here: one texture on the GPU, one for ray tracing.
    CHECK(model.textures.size() == 3);
    CHECK(textures.size() == 1 + unique_textures(*f.db->model(h)));
    CHECK(model.textures[0].handle == model.textures[2].handle);
    CHECK(gpu->stats().resident_bytes == gpu->placeholder().bytes + model.bytes / 3 * 2);  // three of one size, two on the GPU
}

TEST_CASE("texture cache retires keys on replacement and cancelled uploads") {
    auto device = ok(rhi::Device::create({}));
    auto gpu = ok(asset_gpu::AssetGpu::create(device, {.upload_bytes_per_frame = 64 << 10, .geometry = false}));
    const auto initial = gpu->texture_cache_entries();
    REQUIRE(initial == 1);  // placeholder
    const auto image = [](std::uint8_t shade, std::uint32_t side = 1) {
        auto model = std::make_shared<Model>();
        auto& texture = model->textures.emplace_back();
        texture.mips = {{side, side, LargeVector<std::uint8_t>(4 * side * side, shade)}};
        build_mips(texture, false);
        return model;
    };
    const auto update = [&](std::shared_ptr<const Model> first, std::shared_ptr<const Model> second) {
        const asset_gpu::Wanted wanted[] = {{.model = {1}, .content = std::move(first)}, {.model = {2}, .content = std::move(second)}};
        auto list = ok(device.begin_commands());
        ok(gpu->update(list, wanted));
        test::Readback{device}.finish(std::move(list));
    };

    const auto fixed = image(12);
    update(fixed, image(12));
    REQUIRE_FALSE(gpu->model({1}).placeholder);
    const auto handle = gpu->model({1}).textures.at(0).handle;
    CHECK(gpu->model({2}).textures.at(0).handle == handle);
    CHECK(gpu->texture_cache_entries() == initial + 1);
    for (std::uint8_t shade = 13; shade < 25; ++shade) {
        update(fixed, image(shade));
        CHECK(gpu->texture_cache_entries() == initial + 2);
    }
    // Reuse the original from a fresh CPU copy, then let the first owner go.
    const auto copy = image(12);
    update(fixed, copy);
    CHECK(gpu->stats().uploaded_bytes == 0);
    update({}, copy);
    CHECK(gpu->model({2}).textures.at(0).handle == handle);
    CHECK(gpu->texture_cache_entries() == initial + 1);

    // The 128² top mip consumes the whole allowance. Retire the unfinished
    // replacement and its still-displayed predecessor in the same frame.
    update({}, image(90, 128));
    REQUIRE(gpu->stats().pending_bytes > 0);
    CHECK(gpu->texture_cache_entries() == initial + 2);
    update({}, {});
    CHECK(gpu->stats().pending_bytes == 0);
    CHECK(gpu->texture_cache_entries() == initial);
}

TEST_CASE("problems are those of the models asked for") {
    Fixture f;
    test::Gltf g;
    Json image = Json::make_object();
    image.set("uri", "data:image/png;base64," + test::base64(test::png(4, 4, std::vector<std::uint8_t>(64, 9))));
    g.add("images", image);
    g.add("samplers", json(R"({"wrapS":33071})"));
    g.add("textures", json(R"({"source":0,"sampler":0})"));
    g.add("materials", json(R"({"pbrMetallicRoughness":{"baseColorTexture":{"index":0,"texCoord":1}}})"));  // the second UV set is not uploaded
    test::add_grid(g, test::grid(2), 0);
    const AssetHandle odd = f.import("a.glb", g.glb()), plain = f.import("b.glb", model_file(4, 10));
    auto gpu = ok(asset_gpu::AssetGpu::create(f.device, {}));
    CHECK(test::upload(*gpu, *f.db, f.device, {{odd}}) == 1);
    CHECK(gpu->stats().problems.size() == 1);
    CHECK(test::upload(*gpu, *f.db, f.device, {{plain}}) == 1);
    CHECK(gpu->stats().problems.empty());
    CHECK(test::upload(*gpu, *f.db, f.device, {{odd}}) == 1);
    CHECK(gpu->stats().problems.size() == 1);
}

TEST_CASE("asset meshes are found by the renderer's MeshSource") {
    Fixture f;
    f.import("a.glb", model_file(8, 10));
    asset_gpu::AssetMeshSource source([&] { return f.db.get(); });
    CHECK(source.find_mesh("a.glb#mesh/nothing") == nullptr);
    CHECK(source.find_mesh("a.glb") == nullptr);
    const auto mesh = source.find_mesh("asset:a.glb#mesh/grid");
    REQUIRE(mesh != nullptr);
    CHECK(mesh->data().indices.size() == 8 * 8 * 6);
    f.import("a.glb", model_file(8, 99));  // texture only
    CHECK(source.find_mesh("a.glb#mesh/grid") == mesh);
    f.import("a.glb", model_file(4, 99));
    const auto next = source.find_mesh("a.glb#mesh/grid");
    REQUIRE(next != nullptr);
    CHECK(next->id() != mesh->id());
}
