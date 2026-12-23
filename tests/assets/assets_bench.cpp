// Import and load times of the Khronos samples. Run a release build by hand:
//   tools/heavy.sh build/release/tests/assets_bench

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <functional>

#include "aether/assets/cooked.h"
#include "aether/assets/import.h"
#include "aether/assets/texture.h"
#include "aether/platform/files.h"

using namespace aether;
using namespace aether::assets;

namespace {

double median_ms(const std::function<bool()>& work) {
    double times[3];
    for (double& t : times) {
        const auto start = std::chrono::steady_clock::now();
        if (!work()) return -1;
        t = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }
    std::ranges::sort(times);
    return times[1];
}

}  // namespace

int main() {
    const std::filesystem::path root = std::filesystem::path(AETHER_SOURCE_DIR) / ".cache/gltf-samples";
    const std::filesystem::path cooked = std::filesystem::temp_directory_path() / "aether-assets-bench.aecook";
    JobSystem jobs;
    std::printf("%u workers\n%-26s %9s %9s %9s %9s %9s %9s %9s\n", jobs.worker_count(), "model", "source MB", "tris",
                "1 thread", "jobs", "cache ms", "cooked MB", "textures");
    for (const char* path : {"BoxTextured/glTF-Binary/BoxTextured.glb", "Fox/glTF-Binary/Fox.glb",
                             "DamagedHelmet/glTF-Binary/DamagedHelmet.glb", "Lantern/glTF-Binary/Lantern.glb",
                             "LightsPunctualLamp/glTF-Binary/LightsPunctualLamp.glb", "FlightHelmet/glTF/FlightHelmet.gltf"}) {
        const auto bundle = read_source(root, path);
        if (!bundle) {
            std::printf("%s: %s (run tests/assets/fetch_samples.sh)\n", path, bundle.error().front().message.c_str());
            return 1;
        }
        std::size_t source = bundle->bytes.size();
        for (const auto& [uri, content] : bundle->files) source += content.size();
        Model model;
        const auto import = [&](JobSystem* with) {
            return median_ms([&] {
                auto result = import_source(*bundle, {}, {}, with);
                if (result) model = std::move(*result);
                return result.has_value();
            });
        };
        const double serial = import(nullptr);
        const double parallel = import(&jobs);
        const std::string file = write_cooked(model, cache_key(*bundle, {}));
        if (!platform::write_file_atomic(cooked, file)) return 1;
        // What a cache hit costs: read the source, hash it, read and check the cooked file.
        const double cached = median_ms([&] {
            const auto again = read_source(root, path);
            if (!again) return false;
            const std::string key = cache_key(*again, {});
            const auto bytes = platform::read_file(cooked);
            if (!bytes) return false;
            const auto back = read_cooked(*bytes);
            return back && back->key == key;
        });
        std::size_t triangles = 0;
        for (const MeshData& mesh : model.meshes) triangles += mesh.triangles();
        const std::string name = std::filesystem::path(path).stem().string();
        std::printf("%-26s %9.2f %9zu %9.1f %9.1f %9.1f %9.2f %9zu\n", name.c_str(), static_cast<double>(source) / 1e6,
                    triangles, serial, parallel, cached, static_cast<double>(file.size()) / 1e6, model.textures.size());
    }
    std::filesystem::remove(cooked);

    std::printf("\n%-26s %10s %10s %11s %11s %11s\n", "model (jobs)", "fast ms", "slow ms", "rgba8 MB", "bc fast MB",
                "bc slow MB");
    for (const char* path : {"BoxTextured/glTF-Binary/BoxTextured.glb", "Fox/glTF-Binary/Fox.glb",
                             "DamagedHelmet/glTF-Binary/DamagedHelmet.glb", "Lantern/glTF-Binary/Lantern.glb",
                             "LightsPunctualLamp/glTF-Binary/LightsPunctualLamp.glb", "FlightHelmet/glTF/FlightHelmet.gltf"}) {
        const auto bundle = read_source(root, path);
        if (!bundle) return 1;
        const auto model = import_source(*bundle, {}, {}, &jobs);
        if (!model) return 1;
        double times[2]{};
        double sizes[2]{};
        for (const auto level : {TextureCompression::fast, TextureCompression::slow}) {
            Model copy = *model;
            const auto start = std::chrono::steady_clock::now();
            if (!compress_textures(copy, level, &jobs)) return 1;
            const std::size_t at = level == TextureCompression::fast ? 0 : 1;
            times[at] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            sizes[at] = static_cast<double>(write_cooked(copy, "k").size()) / 1e6;
        }
        std::printf("%-26s %10.0f %10.0f %11.2f %11.2f %11.2f\n", std::filesystem::path(path).stem().string().c_str(),
                    times[0], times[1], static_cast<double>(write_cooked(*model, "k").size()) / 1e6, sizes[0], sizes[1]);
    }
    return 0;
}
