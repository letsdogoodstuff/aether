// Texel bytes go once they are uploaded and come back from the cooked file for whoever needs them next.

#include <algorithm>
#include <chrono>
#include <format>
#include <fstream>
#include <memory>
#include <thread>

#include "aether/asset_gpu/asset_gpu.h"
#include "aether/assets/database.h"
#include "aether/assets/pixels.h"
#include "aether/render/asset_source.h"
#include "aether/render/renderer.h"
#include "aether/scene/world.h"
#include "gltf_builder.h"

using namespace aether;
using namespace aether::assets;
using test::json;
using test::ok;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

namespace {

std::string model(int size, std::uint32_t seed) {
    test::Gltf g;
    std::vector<std::uint8_t> texels(static_cast<std::size_t>(size) * static_cast<std::size_t>(size) * 4, 255);
    for (std::size_t i = 0; i < texels.size(); i += 4) {
        seed = seed * 1664525 + 1013904223;
        texels[i] = static_cast<std::uint8_t>(seed >> 24), texels[i + 1] = static_cast<std::uint8_t>(seed >> 16);
    }
    Json image = Json::make_object();
    image.set("uri", "data:image/png;base64," + test::base64(test::png(size, size, texels)));
    g.add("images", image);
    g.add("textures", json(R"({"source":0})"));
    g.add("materials", json(R"({"emissiveTexture":{"index":0},"emissiveFactor":[1,1,1],"doubleSided":true})"));
    test::add_grid(g, test::grid(8), 0);
    return g.glb();
}

// A database over a folder of its own, with a.glb imported and its textures final.
struct Fixture {
    test::TempDir dir;
    JobSystem jobs{3};
    std::unique_ptr<AssetDatabase> db;
    AssetHandle handle{};
    explicit Fixture(bool release = true, int size = 512) {
        dir.write("a.glb", model(size, 7));
        db = ok(AssetDatabase::open({.root = dir.path, .cache_dir = dir.path / ".cache", .release_pixels = release}, jobs));
        handle = ok(db->request_import("a.glb"));
        settle();
    }
    void settle() {
        do {
            db->wait_idle();
            db->apply_completed();
        } while (db->pending() != 0 || db->encoding() != 0);
    }
    std::shared_ptr<const Model> content() const { return db->model(handle); }
    Pixels& pixels() const { return *content()->pixels; }
    std::filesystem::path cooked() const { return dir.path / ".cache" / (db->info(handle)->content_hash + ".aecook"); }
};

void damage(const std::filesystem::path& file) {
    std::fstream out(file, std::ios::in | std::ios::out | std::ios::binary);
    out.seekp(static_cast<std::streamoff>(std::filesystem::file_size(file) / 2));
    out.write("damaged", 7);
}

}  // namespace

TEST_CASE("published models keep sizes but not texels, and two readers cause one read") {
    const Fixture whole(false), f;
    const std::vector<TextureData>& expected = whole.content()->textures;
    REQUIRE(f.content()->pixels);
    REQUIRE(f.content()->textures.size() == 1);
    CHECK(f.content()->textures[0].mips.size() == expected[0].mips.size());
    CHECK(f.content()->textures[0].mips[0].width == 512);
    for (const Mip& mip : f.content()->textures[0].mips) CHECK(mip.bytes.empty());
    CHECK(f.content()->meshes == whole.content()->meshes);  // geometry stays
    CHECK(f.pixels().in_memory());                          // nobody has uploaded them yet
    CHECK(*f.pixels().get() == expected);
    f.pixels().uploaded();
    CHECK_FALSE(f.pixels().in_memory());

    std::shared_ptr<const Pixels::Textures> one, two;
    {
        std::jthread a([&] { one = f.pixels().wait(); });
        std::jthread b([&] { two = f.pixels().wait(); });
    }
    REQUIRE(one);
    CHECK(one == two);
    CHECK(f.pixels().reads() == 1);
    CHECK(*one == expected);
}

TEST_CASE("a cooked file that is damaged or deleted is made again from the source; without both, it says so") {
    const Fixture whole(false);
    Fixture f;
    const auto lose = [&](const auto& how) {
        f.pixels().uploaded();
        how(f.cooked());
    };

    SUBCASE("damaged") {
        lose(damage);
        const std::shared_ptr<const Model> before = f.content();
        CHECK(before->pixels->wait() == nullptr);
        CHECK(before->pixels->lost());
        CHECK(before->pixels->failure().find("damaged") != std::string::npos);
        f.db->apply_completed();
        CHECK(f.db->unfinished() != 0);
        f.settle();
    }
    SUBCASE("deleted") {
        lose([](const auto& file) { std::filesystem::remove(file); });
        f.db->check_pixels();
        CHECK(f.db->unfinished() != 0);
        f.settle();
    }
    REQUIRE(f.content()->pixels);
    CHECK_FALSE(f.pixels().lost());
    CHECK(*f.pixels().get() == whole.content()->textures);
    CHECK(std::filesystem::exists(f.cooked()));
}

TEST_CASE("with source and cooked file both gone, the last version stays and nothing keeps trying") {
    Fixture f;
    f.pixels().uploaded();
    std::filesystem::remove(f.cooked());
    std::filesystem::remove(f.dir.path / "a.glb");
    f.db->check_pixels();
    f.settle();
    CHECK(f.db->info(f.handle)->status == AssetStatus::stale);
    CHECK(f.pixels().lost());
    CHECK(f.pixels().wait() == nullptr);
    CHECK(f.db->unfinished() == 0);
    f.db->check_pixels();
    CHECK(f.db->pending() == 0);
}

TEST_CASE("another renderer reads the texels again and draws the same picture; it ends when they cannot be read") {
    Fixture f(true, 1024);
    scene::World world;
    ok(world.create({scene::Transform{}, scene::MeshRenderer{.mesh = "a.glb#mesh/grid"}}));
    render::AssetSource source([&] { return f.db.get(); });
    render::Extractor extractor(&source);
    render::RenderCamera camera;
    camera.transform.m = {1, 0, 0, 0, 0, 0.8f, -0.6f, 0, 0, 0.6f, 0.8f, 0, 0, 1.2f, 1.6f, 1};
    camera.previous_transform = camera.transform;
    rhi::Device device = ok(rhi::Device::create({}));
    const auto draw = [&] {
        auto renderer = ok(render::Renderer::create(device, {.shaders = AETHER_SHADER_DIR}));
        return ok(renderer->render({.scene = extractor.extract(world, 1, 0), .camera = camera, .width = 256, .height = 256, .frames = 1, .ev100 = 10.0f}));
    };
    const auto incomplete = [](const render::RenderResult& r) {
        return std::ranges::any_of(r.warnings, [](const std::string& w) { return w.starts_with("textures_incomplete: "); });
    };

    const auto timed_draw = [&](const char* what) {
        const auto start = Clock::now();
        auto result = draw();
        MESSAGE(what << ": " << std::chrono::duration<double, std::milli>(Clock::now() - start).count() << " ms");
        return result;
    };
    const render::RenderResult first = timed_draw("first renderer, texels in memory");
    CHECK_FALSE(f.pixels().in_memory());  // uploaded, so gone
    CHECK(f.pixels().reads() == 0);
    const render::RenderResult second = timed_draw("second renderer, texels read again");
    CHECK(f.pixels().reads() == 1);
    CHECK_FALSE(f.pixels().in_memory());
    CHECK(first.images[0].bytes == second.images[0].bytes);
    CHECK_FALSE(incomplete(second));

    std::filesystem::remove(f.cooked());
    const render::RenderResult without = draw();  // returns, although the read fails
    CHECK(incomplete(without));
    CHECK(without.images[0].bytes != first.images[0].bytes);

    // The database notices at its next tick and makes the file again.
    f.db->apply_completed();
    f.settle();
    CHECK(draw().images[0].bytes == first.images[0].bytes);
}

TEST_CASE("the first live picture of a world waits for textures, but not for one that cannot be read, and not for ever") {
    rhi::Device device = ok(rhi::Device::create({}));
    render::RenderCamera camera;
    camera.transform.m = {1, 0, 0, 0, 0, 0.8f, -0.6f, 0, 0, 0.6f, 0.8f, 0, 0, 1.2f, 1.6f, 1};
    std::vector<std::string> names{"a.glb"};
    const auto first = [&](Fixture& f, const auto& before, const auto& after) {
        scene::World world;
        for (const std::string& name : names) ok(world.create({scene::Transform{}, scene::MeshRenderer{.mesh = name + "#mesh/grid"}}));
        render::AssetSource source([&] { return f.db.get(); });
        render::Extractor extractor(&source);
        auto renderer = ok(render::Renderer::create(device, {.shaders = AETHER_SHADER_DIR}));
        const auto picture = [&] { return ok(renderer->live({.scene = extractor.extract(world, 1, 0), .camera = camera, .width = 256, .height = 256})); };
        before();
        const auto start = Clock::now();
        const render::LiveResult r = picture();
        const double seconds = std::chrono::duration<double>(Clock::now() - start).count();
        MESSAGE("the first picture after " << seconds << " s, whole " << r.whole << ", missing '" << r.missing << "'");
        after(r, seconds, picture, world);
        ok(renderer->finish_live());
    };
    SUBCASE("read in time") {
        Fixture f;
        f.pixels().uploaded();
        CHECK_FALSE(f.pixels().in_memory());
        first(f, [] {}, [&](const render::LiveResult& r, double seconds, const auto&, scene::World&) {
            CHECK(f.pixels().reads() == 1);
            CHECK(r.whole);
            CHECK(r.missing.empty());
            CHECK(seconds < 4);
        });
    }
    SUBCASE("damaged") {
        Fixture f;
        f.pixels().uploaded();
        damage(f.cooked());
        first(f, [] {}, [&](const render::LiveResult& r, double seconds, const auto&, scene::World&) {
            CHECK(f.pixels().lost());
            CHECK(r.whole);  // nothing more will come
            CHECK(r.missing.empty());
            CHECK(seconds < 4);
        });
    }
#ifndef _WIN32
    SUBCASE("not read in 5 seconds") {
        Fixture f;
        // More than are read at a time, so that some wait for their turn even when nothing is being read.
        std::vector<AssetHandle> handles{f.handle};
        for (std::uint32_t i = 1; i < 9; ++i) {
            const std::string name = std::format("{}.glb", i);
            f.dir.write(name, model(512, 100 + i));
            handles.push_back(ok(f.db->request_import(name)));
            if (i < 5) names.push_back(name);
        }
        f.settle();
        const auto texels = [&](std::size_t i) { return f.db->model(handles[i])->pixels; };
        for (std::size_t i = 0; i < handles.size(); ++i) texels(i)->uploaded();
        // One thread reads all files, and rests after each for as long as its size calls for. This one is 9 GB of nothing that nobody may read.
        const std::filesystem::path file = f.dir.path / "large";
        std::ofstream(file).close();
        std::filesystem::resize_file(file, 9'000'000'000);
        std::filesystem::permissions(file, std::filesystem::perms::none);
        const auto large = std::make_shared<Pixels>(file, "", std::make_shared<const Pixels::Textures>());
        large->uploaded();
        first(f, [&] { CHECK(large->get() == nullptr); }, [&](const render::LiveResult& r, double seconds, const auto& picture, scene::World& world) {
            CHECK(seconds > 4.9);
            CHECK(seconds < 7);
            CHECK_FALSE(r.whole);
            CHECK(r.missing == "image0, image0, image0, image0, image0");
            const auto start = Clock::now();
            const render::LiveResult next = picture();
            CHECK(std::chrono::duration<double>(Clock::now() - start).count() < 1);  // it waits once, and says so once
            CHECK(next.missing.empty());
            CHECK_FALSE(next.whole);
            // What the world names from now on does not belong to its beginning.
            for (int i = 5; i < 9; ++i) ok(world.create({scene::Transform{}, scene::MeshRenderer{.mesh = std::format("{}.glb#mesh/grid", i)}}));
            bool whole = false;
            for (int i = 0; i < 2000 && !whole; ++i, std::this_thread::sleep_for(5ms)) whole = picture().whole;
            CHECK(whole);
            for (std::size_t i = 0; i < 5; ++i) CHECK(texels(i)->reads() == 1);
            CHECK(texels(8)->reads() == 0);
        });
    }
#endif
}

TEST_CASE("the thread that records frames does not wait for a read") {
    Fixture f(true, 2048);
    rhi::Device device = ok(rhi::Device::create({}));
    f.pixels().uploaded();
    auto gpu = ok(asset_gpu::AssetGpu::create(device, {.geometry = false}));
    const AssetHandle handles[] = {f.handle};
    double longest = 0, main_longest = 0;
    int waiting_frames = 0;
    for (int frame = 0; frame < 2000; ++frame) {
        const auto main = Clock::now();
        f.db->check_pixels();
        f.db->apply_completed();
        const auto wanted = asset_gpu::resolve(*f.db, handles);
        main_longest = std::max(main_longest, std::chrono::duration<double, std::milli>(Clock::now() - main).count());
        auto list = ok(device.begin_commands(rhi::QueueType::graphics, "upload"));
        const auto start = Clock::now();
        ok(gpu->update(list, wanted));
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        ok(device.wait(ok(device.submit(std::move(list)))));
        if (gpu->stats().reading != 0) ++waiting_frames, longest = std::max(longest, ms);
        if (gpu->stats().resident_models == 1) break;
        std::this_thread::sleep_for(1ms);
    }
    MESSAGE("while reading (" << waiting_frames << " frames): update at most " << longest << " ms; database calls at most " << main_longest << " ms");
    CHECK(gpu->stats().resident_models == 1);
    CHECK(waiting_frames > 0);
    CHECK(longest < 2);
    CHECK(main_longest < 2);
}
