// What the process is charged for after imports. macOS keeps large blocks that are freed to malloc
// and counts them against the process, so this looks at the footprint itself.

#include <mach/mach.h>

#include <chrono>
#include <cstdio>
#include <thread>

#include "aether/assets/database.h"
#include "gltf_builder.h"

#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define AETHER_SANITIZED 1  // shadow memory and quarantines make the footprint meaningless
#endif
#endif

using namespace aether;
using namespace aether::assets;
using test::json;
using test::ok;

namespace {

struct Footprint {
    double now = 0, peak = 0;  // MB
};
Footprint footprint() {
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count);
    return {static_cast<double>(info.phys_footprint) / 1e6, static_cast<double>(info.ledger_phys_footprint_peak) / 1e6};
}

// Four 1024x1024 textures and a fine grid: every buffer of the import is a large one.
std::string heavy_model(int seed) {
    test::Gltf g;
    constexpr int size = 1024;
    std::vector<std::uint8_t> pixels(std::size_t{size} * size * 4, 255);
    for (int t = 0; t < 4; ++t) {
        for (int y = 0; y < size; ++y) {
            for (int x = 0; x < size; ++x) {
                const std::size_t at = static_cast<std::size_t>(y * size + x) * 4;
                pixels[at] = static_cast<std::uint8_t>(x / 4 + seed * 16);
                pixels[at + 1] = static_cast<std::uint8_t>(y / 4 + t * 32);
                pixels[at + 2] = static_cast<std::uint8_t>((x + y) / 8);
            }
        }
        Json image = Json::make_object();
        image.set("uri", "data:image/png;base64," + test::base64(test::png(size, size, pixels)));
        g.add("images", image);
        g.add("textures", json(R"({"source":)" + std::to_string(t) + "}"));
    }
    g.add("materials", json(R"({"pbrMetallicRoughness":{"baseColorTexture":{"index":0},"metallicRoughnessTexture":{"index":1}},
        "normalTexture":{"index":2},"emissiveTexture":{"index":3}})"));
    test::add_grid(g, test::grid(200), 0);
    return g.glb();
}

}  // namespace

// Imports the files together, as a client would, and reports what it cost.
void measure(const test::TempDir& dir, const std::vector<std::string>& files, double peak_limit) {
    JobSystem jobs;
    auto db = ok(AssetDatabase::open({.root = dir.path, .cache_dir = dir.path / ".cache"}, jobs));

    const Footprint before = footprint();
    const auto start = std::chrono::steady_clock::now();
    for (const std::string& file : files) ok(db->request_import(file));
    double visible = 0;
    while (db->pending() != 0 || db->encoding() != 0) {
        db->apply_completed();
        if (visible == 0 && db->pending() == 0) visible = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    db->wait_idle();
    db->apply_completed();
    const double done = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

    double live = 0;
    for (const AssetInfo& a : db->search({.type = AssetType::model}).items) live += static_cast<double>(a.memory_bytes) / 1e6;
    const Footprint after = footprint();
    std::printf("visible after %.2f s, encoded after %.2f s; live %.0f MB; footprint %.0f -> %.0f MB, peak %.0f MB\n",
                visible, done, live, before.now, after.now, after.peak);
    CHECK(live > 20);
#ifndef AETHER_SANITIZED
    CHECK(after.now - before.now <= live + 100);
    if (peak_limit > 0) CHECK(after.peak <= peak_limit);
#else
    (void)peak_limit;
#endif
}

TEST_CASE("after importing, the footprint is what is kept and little more") {
    test::TempDir dir;
    std::vector<std::string> files;
    for (int i = 0; i < 5; ++i) {
        files.push_back("m" + std::to_string(i) + ".glb");
        dir.write(files.back(), heavy_model(i));
    }
    measure(dir, files, 0);
}

// The five imports the targets are stated for. Needs tests/assets/fetch_samples.sh; run it alone, so that the peak
// is its own: assets_memory_tests --test-case=samples* (skipped by default).
TEST_CASE("samples: five imports stay under the peak" * doctest::skip()) {
    namespace fs = std::filesystem;
    const fs::path samples = fs::path(AETHER_SOURCE_DIR) / ".cache/gltf-samples";
    REQUIRE(fs::exists(samples));
    test::TempDir dir;
    const std::pair<const char*, const char*> copies[] = {{"DamagedHelmet/glTF-Binary", "a"}, {"Lantern/glTF-Binary", "b"},
                                                          {"FlightHelmet/glTF", "c"}, {"LightsPunctualLamp/glTF-Binary", "d"},
                                                          {"DamagedHelmet/glTF-Binary", "e"}};
    for (const auto& [from, to] : copies) fs::copy(samples / from, dir.path / to);
    measure(dir, {"a/DamagedHelmet.glb", "b/Lantern.glb", "c/FlightHelmet.gltf", "d/LightsPunctualLamp.glb", "e/DamagedHelmet.glb"}, 800);
}
