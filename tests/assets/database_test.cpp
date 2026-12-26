#include <doctest/doctest.h>

#include <algorithm>
#include <condition_variable>
#include <fstream>
#include <iterator>
#include <mutex>
#include <thread>

#include "aether/assets/database.h"
#include "aether/assets/scene.h"
#include "aether/assets/texture.h"
#include "gltf_builder.h"

using namespace aether;
using namespace aether::assets;
using test::Gltf;
using test::json;
using test::ok;

namespace {

std::string model_with(int cells, const char* mesh = "body", const char* colour = "[1,0,0,1]") {
    Gltf g;
    Json material = json(R"({"name":"paint","pbrMetallicRoughness":{}})");
    Json pbr = Json::make_object();
    pbr.set("baseColorFactor", json(colour));
    material.set("pbrMetallicRoughness", pbr);
    g.add("materials", material);
    test::add_grid(g, test::grid(cells), 0, mesh);
    return g.glb();
}

struct Fixture {
    test::TempDir dir;
    JobSystem jobs{3};
    Logger log;
    std::unique_ptr<AssetDatabase> db;
    Fixture() { reopen(); }
    void reopen() {
        db.reset();
        db = ok(AssetDatabase::open({.root = dir.path, .cache_dir = dir.path / ".cache"}, jobs, &log));
    }
    // Polls until a change has been seen twice and imported.
    std::vector<ImportEvent> reload() {
        CHECK(db->poll_files().empty());  // first sighting
        CHECK_FALSE(db->poll_files().empty());
        db->wait_idle();
        return db->apply_completed();
    }
};

}  // namespace

TEST_CASE("imports appear at apply_completed, behind handles that survive reimport and restart") {
    Fixture f;
    f.dir.write("m/car.glb", model_with(8));
    const AssetHandle handle = ok(f.db->request_import("m/car.glb"));
    f.db->wait_idle();
    CHECK(f.db->info(handle)->status == AssetStatus::pending);  // not until the tick boundary
    CHECK(f.db->model(handle) == nullptr);
    auto events = f.db->apply_completed();
    REQUIRE(events.size() == 1);
    CHECK(events[0].ok);
    CHECK(events[0].changed);
    CHECK_FALSE(events[0].cache_hit);
    CHECK(f.db->pending() == 0);

    const AssetInfo info = *f.db->info(handle);
    CHECK(info.status == AssetStatus::ready);
    CHECK(info.version == 1);
    CHECK(info.triangles == 128);
    CHECK(info.materials == 1);
    CHECK(info.memory_bytes > 1000);
    CHECK(info.bounds.max.x == 1);
    const AssetHandle mesh = *f.db->find("asset:m/car.glb#mesh/body");
    const AssetHandle paint = *f.db->find("m/car.glb#material/paint");
    CHECK(f.db->index_of(mesh) == 0u);
    CHECK(f.db->info(mesh)->dependencies == std::vector<std::string>{"m/car.glb#material/paint"});
    CHECK(write_json(to_json(*f.db->info(mesh))).find("\"triangles\":128") != std::string::npos);
    const auto old = f.db->model(mesh);

    // Geometry changes: same handles, the mesh's version rises, the material's does not.
    f.dir.write("m/car.glb", model_with(12));
    events = f.reload();
    REQUIRE(events.size() == 1);
    CHECK(events[0].changed);
    CHECK(*f.db->find("m/car.glb#mesh/body") == mesh);
    CHECK(f.db->info(mesh)->version == 2);
    CHECK(f.db->info(mesh)->triangles == 288);
    CHECK(f.db->info(paint)->version == 1);
    CHECK(old->meshes[0].triangles() == 128);  // holders of the old content are unaffected

    // A restart finds the cooked file.
    f.reopen();
    ok(f.db->request_import("m/car.glb"));
    f.db->wait_idle();
    events = f.db->apply_completed();
    CHECK(events[0].cache_hit);
    CHECK(f.db->info(*f.db->find("m/car.glb"))->triangles == 288);
}

TEST_CASE("a failed reimport keeps the last good version and says why") {
    Fixture f;
    f.dir.write("car.glb", model_with(8));
    const AssetHandle handle = ok(f.db->import_now("car.glb"));
    f.dir.write("car.glb", model_with(8).substr(0, 100));
    auto events = f.reload();
    REQUIRE(events.size() == 1);
    CHECK_FALSE(events[0].ok);
    AssetInfo info = *f.db->info(handle);
    CHECK(info.status == AssetStatus::stale);
    CHECK(info.version == 1);
    CHECK(info.triangles == 128);
    REQUIRE_FALSE(info.errors.empty());
    CHECK(info.errors[0].message.find("truncated") != std::string::npos);
    CHECK(f.db->model(handle) != nullptr);
    CHECK_FALSE(f.log.query({.min_level = LogLevel::error}).empty());
    CHECK(f.db->poll_files().empty());  // the broken file is not retried until it changes again

    f.dir.write("car.glb", model_with(10));
    f.reload();
    info = *f.db->info(handle);
    CHECK(info.status == AssetStatus::ready);
    CHECK(info.version == 2);
    CHECK(info.errors.empty());

    // Never imported successfully: failed, and fixed once the missing buffer arrives.
    Gltf g;
    test::add_grid(g, test::grid(2));
    f.dir.write("late.gltf", g.text("late.bin"));
    CHECK_FALSE(f.db->import_now("late.gltf").has_value());
    const AssetHandle late = *f.db->find("late.gltf");
    CHECK(f.db->info(late)->status == AssetStatus::failed);
    f.dir.write("late.bin", g.bin);
    f.reload();
    CHECK(f.db->info(late)->status == AssetStatus::ready);
    CHECK(f.db->info(late)->dependencies == std::vector<std::string>{"late.bin"});

    // A dependency change reimports too.
    Gltf bigger;
    test::add_grid(bigger, test::grid(3));
    f.dir.write("late.gltf", g.text("late.bin"));
    f.dir.write("late.bin", g.bin + std::string(4, '\0'));
    events = f.reload();
    CHECK(events.at(0).ok);
}

TEST_CASE("sub-assets that disappear are marked removed; corrupt cache files are rebuilt") {
    Fixture f;
    f.dir.write("a.glb", model_with(4, "old"));
    ok(f.db->import_now("a.glb"));
    const AssetHandle old = *f.db->find("a.glb#mesh/old");
    f.dir.write("a.glb", model_with(5, "new"));
    f.reload();
    CHECK(f.db->info(old)->status == AssetStatus::removed);
    CHECK(f.db->model(old) == nullptr);
    CHECK(f.db->search({.text = "#mesh/"}).total == 1);

    for (const auto& entry : std::filesystem::directory_iterator(f.dir.path / ".cache")) {
        std::filesystem::resize_file(entry.path(), 40);
    }
    f.reopen();
    const AssetHandle a = ok(f.db->import_now("a.glb"));
    const AssetInfo info = *f.db->info(a);
    REQUIRE_FALSE(info.warnings.empty());
    CHECK(info.warnings[0].code == "cache_corrupt");
}

TEST_CASE("superseded requests apply only the newest") {
    Fixture f;
    f.dir.write("a.glb", model_with(4));
    ok(f.db->request_import("a.glb"));
    ImportSettings settings;
    settings.scale = 3;
    const AssetHandle a = ok(f.db->request_import("a.glb", settings));
    f.db->wait_idle();
    CHECK(f.db->apply_completed().size() == 1);
    CHECK(f.db->info(a)->bounds.max.x == 3);
    CHECK_FALSE(f.db->request_import("../a.glb").has_value());
    CHECK_FALSE(f.db->request_import("a.txt").has_value());
}

TEST_CASE("search, unused and duplicates") {
    Fixture f;
    const std::string image = test::png(4, 4, std::vector<std::uint8_t>(64, 128));
    f.dir.write("trees/pine.glb", model_with(16, "trunk"));
    f.dir.write("trees/pine_copy.glb", model_with(16, "stem"));
    f.dir.write("props/rock.glb", model_with(4, "rock", "[0,1,0,1]"));
    f.dir.write("textures/a.png", image);
    f.dir.write("textures/b.png", image);
    f.dir.write("broken.glb", "glTF");
    CHECK(ok(f.db->scan()) == 6);
    CHECK(ok(f.db->scan()) == 0);

    CHECK(f.db->search({.type = AssetType::model}).total == 4);
    CHECK(f.db->search({.type = AssetType::mesh}).total == 3);
    CHECK(f.db->search({.status = AssetStatus::failed}).total == 1);
    CHECK(f.db->search({.text = "PINE"}).total == 6);
    CHECK(f.db->search({.type = AssetType::mesh, .min_triangles = 100}).total == 2);
    const AssetPage page = f.db->search({.offset = 1, .limit = 2});
    CHECK(page.items.size() == 2);
    CHECK(page.total > 2);

    const auto groups = f.db->duplicates();
    const auto grouped = [&](std::string_view a, std::string_view b) {
        return std::ranges::any_of(groups, [&](const auto& group) {
            const auto has = [&](std::string_view ref) {
                return std::ranges::any_of(group, [&](const AssetInfo& i) { return i.ref == ref; });
            };
            return has(a) && has(b);
        });
    };
    CHECK(grouped("trees/pine.glb#mesh/trunk", "trees/pine_copy.glb#mesh/stem"));
    CHECK(grouped("trees/pine.glb#material/paint", "trees/pine_copy.glb#material/paint"));
    CHECK(grouped("textures/a.png", "textures/b.png"));
    CHECK_FALSE(grouped("props/rock.glb#material/paint", "trees/pine.glb#material/paint"));

    scene::World world;
    ok(instantiate(world, *f.db->model(*f.db->find("trees/pine.glb")), "trees/pine.glb", "pine"));
    ok(world.create({scene::Material{.base_color_texture = "textures/a.png"}}));
    const auto unused = f.db->unused(asset_references(world.snapshot()));
    const auto is_unused = [&](std::string_view ref) {
        return std::ranges::any_of(unused, [&](const AssetInfo& i) { return i.ref == ref; });
    };
    CHECK_FALSE(is_unused("trees/pine.glb"));
    CHECK_FALSE(is_unused("trees/pine.glb#mesh/trunk"));
    CHECK_FALSE(is_unused("trees/pine.glb#material/paint"));
    CHECK_FALSE(is_unused("textures/a.png"));
    CHECK(is_unused("textures/b.png"));
    CHECK(is_unused("props/rock.glb"));
    CHECK(is_unused("props/rock.glb#mesh/rock"));
}

TEST_CASE("the ray-triangle budget is reported, and many imports run together") {
    test::TempDir dir;
    for (int i = 0; i < 12; ++i) dir.write("m" + std::to_string(i) + ".glb", model_with(4 + i));
    JobSystem jobs(4);
    Logger log;
    auto db = ok(AssetDatabase::open({.root = dir.path, .cache_dir = {}, .max_unique_ray_triangles = 10}, jobs, &log));
    for (int i = 0; i < 12; ++i) ok(db->request_import("m" + std::to_string(i) + ".glb"));
    std::size_t seen = 0;
    while (seen < 12) {
        seen += db->apply_completed().size();
        std::this_thread::yield();
    }
    const AssetPage page = db->search({.type = AssetType::model, .with_warnings = true});
    CHECK(page.total == 12);
    CHECK(page.items[0].warnings.back().code == "ray_triangle_budget");
    ok(db->request_import("m0.glb"));  // destroyed while running
}

namespace {

std::string textured(std::uint8_t shade, int size = 64) {
    Gltf g;
    const std::string image = test::png(size, size, std::vector<std::uint8_t>(static_cast<std::size_t>(size) * static_cast<std::size_t>(size) * 4, shade));
    Json ref = Json::make_object();
    ref.set("uri", "data:image/png;base64," + test::base64(image));
    g.add("images", ref);
    g.add("textures", json(R"({"source":0})"));
    g.add("materials", json(R"({"name":"skin","pbrMetallicRoughness":{"baseColorTexture":{"index":0}}})"));
    test::add_grid(g, test::grid(2), 0);
    return g.glb();
}

// Holds the only worker of a JobSystem until released, so that queued encodes cannot start.
struct Gate {
    std::mutex mutex;
    std::condition_variable changed;
    bool open = false, entered = false;
    JobSystem::Handle job;
    explicit Gate(JobSystem& jobs) {
        job = jobs.submit([this] {
            std::unique_lock lock(mutex);
            entered = true;
            changed.notify_all();
            changed.wait(lock, [this] { return open; });
        });
        std::unique_lock lock(mutex);
        changed.wait(lock, [this] { return entered; });
    }
    void release() {
        const std::lock_guard lock(mutex);
        open = true;
        changed.notify_all();
    }
    ~Gate() { release(); }
};

std::size_t cooked_files(const std::filesystem::path& dir) {
    std::size_t n = 0;
    for (const auto& e : std::filesystem::directory_iterator(dir)) n += e.path().extension() == ".aecook";
    return n;
}

}  // namespace

TEST_CASE("an import appears uncompressed at once and compressed when the encode is done") {
    test::TempDir dir;
    dir.write("a.glb", textured(100));
    JobSystem jobs(1);
    DatabaseConfig config{.root = dir.path, .cache_dir = dir.path / ".cache"};
    auto db = ok(AssetDatabase::open(config, jobs));
    Gate gate(jobs);
    const AssetHandle a = ok(db->import_now("a.glb"));
    const AssetHandle texture = *db->find("a.glb#texture/image0");
    CHECK(db->model(a)->textures[0].format == TextureFormat::rgba8);
    CHECK(db->info(a)->encoding);
    CHECK(db->encoding() == 1);
    CHECK(db->pending() == 0);
    CHECK(cooked_files(config.cache_dir) == 0);  // only the final form is cached
    const std::uint64_t raw = db->info(a)->memory_bytes;
    const std::string hash = db->info(texture)->content_hash;

    gate.release();
    db->wait_idle();
    const auto events = db->apply_completed();
    REQUIRE(events.size() == 1);
    CHECK(events[0].textures_encoded);
    CHECK(events[0].changed);
    CHECK(db->model(a)->textures[0].format == TextureFormat::bc7);
    CHECK_FALSE(db->info(a)->encoding);
    CHECK(db->info(a)->version == 2);
    CHECK(db->info(texture)->version == 2);
    CHECK(db->info(texture)->content_hash == hash);
    CHECK(db->info(*db->find("a.glb#material/skin"))->version == 1);
    CHECK(db->info(a)->memory_bytes < raw);
    CHECK(cooked_files(config.cache_dir) == 1);

    // Without a cache, importing the same content again keeps the encoded textures.
    {
        auto bare = ok(AssetDatabase::open({.root = dir.path, .cache_dir = {}}, jobs));
        const AssetHandle b = ok(bare->import_now("a.glb"));
        bare->wait_idle();
        bare->apply_completed();
        ok(bare->import_now("a.glb"));
        CHECK(bare->model(b)->textures[0].format == TextureFormat::bc7);
        CHECK(bare->info(b)->version == 2);
        CHECK(bare->encoding() <= 1);  // a redundant encode may run; its result is dropped
        bare->wait_idle();
        CHECK(bare->apply_completed().empty());
    }
    // From the cache it is final at once; packaging quality is another key and another encode.
    db = ok(AssetDatabase::open(config, jobs));
    const AssetHandle again = ok(db->import_now("a.glb"));
    CHECK(db->model(again)->textures[0].format == TextureFormat::bc7);
    CHECK_FALSE(db->info(again)->encoding);
    ImportSettings package;
    package.compression = TextureCompression::slow;
    ok(db->import_now("a.glb", package));
    db->wait_idle();
    db->apply_completed();
    CHECK(db->model(again)->textures[0].format == TextureFormat::bc7);
    CHECK_FALSE(db->info(again)->encoding);
    CHECK(cooked_files(config.cache_dir) == 2);
}

TEST_CASE("an encode overtaken by a new version is dropped; closing stops encodes") {
    test::TempDir dir;
    dir.write("a.glb", textured(10));
    JobSystem jobs(1);
    auto db = ok(AssetDatabase::open({.root = dir.path, .cache_dir = {}}, jobs));
    {
        Gate gate(jobs);
        const AssetHandle a = ok(db->import_now("a.glb"));
        dir.write("a.glb", textured(200));
        ok(db->import_now("a.glb"));
        CHECK(db->model(a)->textures[0].mips[0].bytes[0] == 200);
        gate.release();
        db->wait_idle();
        const auto events = db->apply_completed();
        REQUIRE(events.size() == 1);
        CHECK(db->model(a)->textures[0].format == TextureFormat::bc7);
        CHECK(read_texel(db->model(a)->textures[0], 0, 0, 0)[0] >= 198);
    }
    for (int i = 0; i < 4; ++i) {
        dir.write("b" + std::to_string(i) + ".glb", textured(static_cast<std::uint8_t>(i)));
        ok(db->request_import("b" + std::to_string(i) + ".glb"));
    }
    db.reset();  // with imports and encodes in flight
}

TEST_CASE("the cache is evicted least recently used first, and deleted sources are forgotten") {
    test::TempDir dir;
    for (int i = 0; i < 3; ++i) dir.write("m" + std::to_string(i) + ".glb", textured(static_cast<std::uint8_t>(i * 40)));
    JobSystem jobs(2);
    DatabaseConfig config{.root = dir.path, .cache_dir = dir.path / ".cache",
                          .settings = {.compression = TextureCompression::none}};
    auto db = ok(AssetDatabase::open(config, jobs));
    ok(db->import_now("m0.glb"));
    const std::uint64_t one = db->trim_cache();
    REQUIRE(one > 0);
    CHECK(cooked_files(config.cache_dir) == 1);

    // Room for two: the third import removes the one used longest ago.
    config.max_cache_bytes = one * 2 + one / 2;
    dir.write(".cache/notes.txt", std::string(1'000'000, 'x'));  // not ours, never removed
    db = ok(AssetDatabase::open(config, jobs));
    const auto age = [&](int hours) {
        for (const auto& e : std::filesystem::directory_iterator(config.cache_dir)) {
            const auto now = std::filesystem::file_time_type::clock::now();
            if (e.path().extension() == ".aecook" && e.last_write_time() > now - std::chrono::minutes(1)) {
                std::filesystem::last_write_time(e.path(), now - std::chrono::hours(hours));
            }
        }
    };
    age(3);  // m0
    ok(db->import_now("m1.glb"));
    age(2);  // m1
    db = ok(AssetDatabase::open(config, jobs));
    CHECK(ok(db->request_import("m0.glb")));  // a hit makes m0 the more recently used
    db->wait_idle();
    CHECK(db->apply_completed().at(0).cache_hit);
    ok(db->import_now("m2.glb"));
    CHECK(cooked_files(config.cache_dir) == 2);
    CHECK(std::filesystem::exists(config.cache_dir / "notes.txt"));
    db = ok(AssetDatabase::open(config, jobs));
    for (const auto& [name, hit] : {std::pair{"m0.glb", true}, std::pair{"m2.glb", true}, std::pair{"m1.glb", false}}) {
        CAPTURE(name);
        ok(db->request_import(name));
        db->wait_idle();
        CHECK(db->apply_completed().at(0).cache_hit == hit);
    }
    // A limit smaller than one file caches nothing and says so.
    config.max_cache_bytes = 16;
    db = ok(AssetDatabase::open(config, jobs));
    CHECK(cooked_files(config.cache_dir) == 0);
    const AssetHandle m0 = ok(db->import_now("m0.glb"));
    CHECK(db->info(m0)->warnings.at(0).code == "cache_skipped");

    const AssetHandle mesh = *db->find("m0.glb#mesh/grid");
    CHECK(db->forget_deleted().empty());
    std::filesystem::remove(dir.path / "m0.glb");
    CHECK(db->info(m0).has_value());
    CHECK(db->forget_deleted() == std::vector<std::string>{"m0.glb"});
    CHECK_FALSE(db->info(m0).has_value());
    CHECK_FALSE(db->info(mesh).has_value());
    CHECK(db->model(mesh) == nullptr);
    CHECK_FALSE(db->find("m0.glb#mesh/grid").has_value());
    CHECK(db->search().total == 0);
    CHECK(db->poll_files().empty());
    dir.write("m0.glb", textured(1));
    CHECK(ok(db->import_now("m0.glb")) != m0);  // handles are not reused
}

TEST_CASE("past the uncompressed limit a model is a reduced preview until the encoder gets to it") {
    test::TempDir dir;
    dir.write("a.glb", textured(10));
    dir.write("b.glb", textured(200, 1024));
    JobSystem jobs{1};
    const auto open = [&](std::size_t limit) {
        return ok(AssetDatabase::open({.root = dir.path, .cache_dir = {}, .max_uncompressed_bytes = limit}, jobs));
    };
    const auto warned = [](const AssetInfo& info) {
        return std::ranges::any_of(info.warnings, [](const Warning& w) { return w.code == "texture_preview"; });
    };
    // What the usual way gives for b in the end.
    auto usual = open(std::size_t{1} << 30);
    const AssetHandle expected = ok(usual->import_now("b.glb"));
    usual->wait_idle();
    usual->apply_completed();

    auto tight = open(1);
    {
        Gate gate(jobs);
        // a is alone and kept as RGBA8; while it waits for the encoder, b does not fit.
        const AssetHandle a = ok(tight->import_now("a.glb"));
        const AssetHandle b = ok(tight->import_now("b.glb"));
        CHECK(tight->model(a)->textures[0].mips[0].width == 64);
        CHECK(tight->model(b)->textures[0].mips[0].width == 512);
        CHECK(tight->model(b)->textures[0].format == TextureFormat::rgba8);
        CHECK(tight->info(b)->encoding);
        CHECK(warned(*tight->info(b)));
        CHECK_FALSE(warned(*tight->info(a)));
        gate.release();
        tight->wait_idle();
        CHECK(tight->apply_completed().size() == 2);
        CHECK(tight->model(b)->textures == usual->model(expected)->textures);
        CHECK(tight->info(b)->version == 2);
        CHECK_FALSE(tight->info(b)->encoding);
        CHECK_FALSE(warned(*tight->info(b)));
    }
    // A source that changed after its preview is not finished from the new file; the next poll takes it.
    {
        auto again = open(1);
        Gate gate(jobs);
        ok(again->import_now("a.glb"));
        const AssetHandle b = ok(again->import_now("b.glb"));
        dir.write("b.glb", textured(90, 1024));
        gate.release();
        again->wait_idle();
        CHECK(again->apply_completed().size() == 1);
        CHECK(again->model(b)->textures[0].mips[0].width == 512);
        CHECK(again->encoding() == 0);
        again->poll_files();
        again->poll_files();
        again->wait_idle();
        again->apply_completed();
        again->wait_idle();
        again->apply_completed();
        CHECK(again->model(b)->textures[0].mips[0].width == 1024);
    }
}

namespace {
float width_of(const Fixture& f, const AssetHandle handle) {
    const auto info = f.db->info(handle);
    return info->bounds.max.x - info->bounds.min.x;
}
std::size_t settings_warnings(const Fixture& f, const AssetHandle handle) {
    return static_cast<std::size_t>(std::ranges::count_if(f.db->info(handle)->warnings, [](const Warning& w) { return w.code == "import_settings"; }));
}
std::string text_of(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}
}  // namespace

TEST_CASE("settings that differ from the default are kept beside the source, across a restart") {
    Fixture f;
    f.dir.write("m/car.glb", model_with(4));
    const auto file = f.dir.path / "m/car.glb.import";
    AssetHandle car = ok(f.db->import_now("m/car.glb"));
    CHECK_FALSE(std::filesystem::exists(file));
    const float width = width_of(f, car);

    ImportSettings settings = f.db->settings_of("m/car.glb");
    settings.scale = 3;
    car = ok(f.db->import_now("m/car.glb", settings));
    CHECK(width_of(f, car) == doctest::Approx(3 * width));
    CHECK(json(text_of(file)) == json(R"({"version":1,"scale":3.0})"));

    f.reopen();
    car = ok(f.db->import_now("m/car.glb"));
    CHECK(width_of(f, car) == doctest::Approx(3 * width));
    CHECK(f.db->settings_of("m/car.glb").scale == 3);

    // A change of the file on disk is a changed source.
    f.dir.write("m/car.glb.import", R"({"version":1,"scale":2})");
    f.reload();
    CHECK(width_of(f, car) == doctest::Approx(2 * width));
    std::filesystem::remove(file);
    f.reload();
    CHECK(width_of(f, car) == doctest::Approx(width));
    f.dir.write("m/car.glb.import", R"({"version":1,"scale":2})");
    f.reload();
    CHECK(width_of(f, car) == doctest::Approx(2 * width));

    settings.scale = 1;
    car = ok(f.db->import_now("m/car.glb", settings));
    CHECK_FALSE(std::filesystem::exists(file));
    CHECK(width_of(f, car) == doctest::Approx(width));
    CHECK(f.db->poll_files().empty());
    CHECK(f.db->poll_files().empty());
}

TEST_CASE("settings of meshlets and the ray proxy, which are gone, are ignored with one note for the project") {
    Fixture f;
    f.dir.write("a.glb", model_with(4));
    f.dir.write("b.glb", model_with(4));
    f.dir.write("a.glb.import", R"({"version":1,"scale":2,"meshlet_max_vertices":32,"meshlet_max_triangles":64,"meshlet_cone_weight":0.5})");
    f.dir.write("b.glb.import", R"({"version":1,"ray_proxy_ratio":0.25,"ray_proxy_max_error":"nonsense"})");
    const AssetHandle a = ok(f.db->import_now("a.glb"));
    const AssetHandle b = ok(f.db->import_now("b.glb"));
    CHECK(width_of(f, a) == doctest::Approx(2 * width_of(f, b)));  // the other settings still count
    CHECK(settings_warnings(f, a) == 0);
    CHECK(settings_warnings(f, b) == 0);
    std::size_t notes = 0;
    for (const LogRecord& r : f.log.query()) notes += r.message.find("no longer exist") != std::string::npos;
    CHECK(notes == 1);
    CHECK(f.log.query({.min_level = LogLevel::warn}).empty());
}

TEST_CASE("a settings file that is newer, strange, broken or elsewhere is kept and reported") {
    Fixture f;
    f.dir.write("a.glb", model_with(4));
    const float width = width_of(f, ok(f.db->import_now("a.glb")));

    f.dir.write("a.glb.import", R"({"version":7,"scale":2,"wobble":true,"max_lods":"many"})");
    AssetHandle a = ok(f.db->import_now("a.glb"));
    CHECK(width_of(f, a) == doctest::Approx(2 * width));
    CHECK(settings_warnings(f, a) == 3);
    ImportSettings settings = f.db->settings_of("a.glb");
    settings.scale = 1;
    a = ok(f.db->import_now("a.glb", settings));
    const Json kept = json(text_of(f.dir.path / "a.glb.import"));
    CHECK(kept.find("version")->as_number() == 7.0);
    CHECK(kept.find("wobble") != nullptr);
    CHECK(kept.find("scale") == nullptr);

    const std::string broken = "{ \"scale\": 2,";
    f.dir.write("a.glb.import", broken);
    a = ok(f.db->import_now("a.glb"));
    CHECK(width_of(f, a) == doctest::Approx(width));
    CHECK(settings_warnings(f, a) == 1);
    settings.scale = 5;
    CHECK_FALSE(f.db->request_import("a.glb", settings).has_value());
    CHECK(text_of(f.dir.path / "a.glb.import") == broken);

    test::TempDir outside;
    outside.write("theirs", R"({"scale":2})");
    std::filesystem::remove(f.dir.path / "a.glb.import");
    std::filesystem::create_symlink(outside.path / "theirs", f.dir.path / "a.glb.import");
    a = ok(f.db->import_now("a.glb"));
    CHECK(width_of(f, a) == doctest::Approx(width));  // not read
    CHECK(settings_warnings(f, a) == 1);
    CHECK_FALSE(f.db->request_import("a.glb", settings).has_value());
    CHECK(text_of(outside.path / "theirs") == R"({"scale":2})");  // nor written
}

namespace {

// A grid textured by "tex/shared.png" beside the model; `cells` makes models that differ.
std::string borrowing(int cells) {
    Gltf g;
    g.add("images", json(R"({"uri":"tex/shared.png"})"));
    g.add("textures", json(R"({"source":0})"));
    g.add("materials", json(R"({"pbrMetallicRoughness":{"baseColorTexture":{"index":0}}})"));
    test::add_grid(g, test::grid(cells), 0);
    return g.glb();
}

std::string checks(std::uint8_t tone) {
    std::vector<std::uint8_t> texels(64 * 64 * 4, 255);
    for (std::size_t i = 0; i < texels.size(); i += 4) texels[i] = (i / 4 % 2) != 0 ? tone : 0;
    return test::png(64, 64, texels);
}

std::size_t files_ending(const std::filesystem::path& dir, std::string_view extension) {
    std::size_t n = 0;
    for (const auto& e : std::filesystem::directory_iterator(dir)) n += e.path().extension() == extension;
    return n;
}

}  // namespace

TEST_CASE("one image used by several models is held, encoded and cached once, and a change reaches all of them") {
    Fixture f;
    f.dir.write("m/tex/shared.png", checks(200));
    f.dir.write("m/a.glb", borrowing(4));
    f.dir.write("m/b.glb", borrowing(5));
    const AssetHandle a = ok(f.db->request_import("m/a.glb"));
    const AssetHandle b = ok(f.db->request_import("m/b.glb"));
    const auto settle = [&] {
        do {
            f.db->wait_idle();
            f.db->apply_completed();
        } while (f.db->pending() != 0 || f.db->encoding() != 0);
    };
    settle();
    const auto levels = [&](AssetHandle h) { return f.db->model(h)->textures.at(0).mips.share(); };
    CHECK(f.db->model(a)->textures[0].format == TextureFormat::bc7);
    CHECK(levels(a) == levels(b));
    CHECK(files_ending(f.dir.path / ".cache", ".aetex") == 1);
    CHECK(files_ending(f.dir.path / ".cache", ".aecook") == 2);

    // A third model of the same image needs no encode: it is final when it first appears.
    f.dir.write("m/c.glb", borrowing(6));
    const AssetHandle c = ok(f.db->import_now("m/c.glb"));
    CHECK_FALSE(f.db->info(c)->encoding);
    CHECK(levels(c) == levels(a));

    // A restart reads three cooked models and one texture.
    f.reopen();
    const AssetHandle a2 = ok(f.db->import_now("m/a.glb"));
    const AssetHandle b2 = ok(f.db->import_now("m/b.glb"));
    CHECK(f.db->model(a2)->textures[0].format == TextureFormat::bc7);
    CHECK(levels(a2) == levels(b2));

    std::weak_ptr<const MipChain::Levels> old = levels(a2);
    const std::string before = f.db->model(a2)->textures[0].content_hash;
    f.dir.write("m/tex/shared.png", checks(90));
    CHECK(f.db->poll_files().empty());
    CHECK(f.db->poll_files().size() == 2);
    settle();
    CHECK(f.db->model(a2)->textures[0].content_hash != before);
    CHECK(levels(a2) == levels(b2));
    CHECK(old.expired());  // the last user let it go
}
