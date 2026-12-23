// Upload time, GPU memory with RGBA8 and with BC, and a readback of every vertex and texel.
// Run by hand on a release build; needs tests/assets/fetch_samples.sh and benchmarks/out.

#include <chrono>
#include <cstdio>

#include "gpu_readback.h"

using namespace aether;
using namespace aether::assets;

int main() {
    const std::filesystem::path root = AETHER_SOURCE_DIR;
    auto device = rhi::Device::create({});
    if (!device) return 1;
    JobSystem jobs;
    struct Case {
        const char* path;
        float nits;
    };
    const Case cases[] = {{".cache/gltf-samples/DamagedHelmet/glTF-Binary/DamagedHelmet.glb", 1000},
                          {".cache/gltf-samples/FlightHelmet/glTF/FlightHelmet.gltf", 1000},
                          {".cache/gltf-samples/Lantern/glTF-Binary/Lantern.glb", 1000},
                          {"benchmarks/out/scenes/furniture_room.glb", 1}};
    std::printf("%s, BC %s\n", device->name().c_str(), device->has(rhi::Capability::bc_textures) ? "yes" : "no");
    std::printf("%-16s %9s %9s %9s %8s %7s %9s %8s %6s %s\n", "model", "rgba8 MB", "bc MB", "driver MB", "ms", "frames",
                "max MB/fr", "vertices", "mips", "readback");
    for (const Case& c : cases) {
        double megabytes[2]{};
        for (const auto compression : {TextureCompression::none, TextureCompression::fast}) {
            ImportSettings settings;
            settings.compression = compression;
            settings.emissive_nits_per_unit = c.nits;
            auto db = AssetDatabase::open({.root = root, .cache_dir = {}}, jobs);
            if (!db) return 1;
            const auto handle = (*db)->import_now(c.path, settings);
            if (!handle) {
                std::printf("%s: %s\n", c.path, handle.error().front().message.c_str());
                return 1;
            }
            (*db)->wait_idle();
            (*db)->apply_completed();
            const std::uint64_t before = device->memory().total;
            auto gpu = asset_gpu::AssetGpu::create(*device, {});
            if (!gpu) return 1;
            std::uint64_t most = 0;
            const auto start = std::chrono::steady_clock::now();
            // Includes a GPU wait after every frame, so it bounds the time from request to shown.
            const std::uint32_t frames = test::upload(**gpu, **db, *device, {{*handle}}, &most);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            const asset_gpu::Model& model = (*gpu)->model(*handle);
            const std::size_t at = compression == TextureCompression::none ? 0 : 1;
            megabytes[at] = static_cast<double>(model.bytes) / 1e6;
            const double driver = static_cast<double>(device->memory().total - before) / 1e6;
            std::size_t vertices = 0, mips = 0;
            test::Readback read{*device};
            const std::string difference = read.differences(model, *(*db)->model(*handle), &vertices, &mips);
            std::printf("%-16s %9.1f %9.1f %9.1f %8.1f %7u %9.1f %8zu %6zu %s\n", std::filesystem::path(c.path).stem().string().c_str(),
                        megabytes[0], megabytes[1], driver, ms, frames, static_cast<double>(most) / 1e6, vertices, mips,
                        difference.empty() ? "identical" : difference.c_str());
            if (!difference.empty()) return 1;
        }
    }
    return 0;
}
