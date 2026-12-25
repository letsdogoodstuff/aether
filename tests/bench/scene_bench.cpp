// 100,000 entities: 100 named groups of 999 named children with transforms and mesh renderers.
// Prints milliseconds (median of 5 runs). Meaningful in the release preset only.
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "aether/platform/files.h"
#include "aether/scene/diff.h"
#include "aether/scene/serialize.h"

using namespace aether;
using namespace aether::scene;

namespace {

constexpr int kRuns = 5;

template <class T>
T must(Result<T> result) {
    if (!result) {
        std::fprintf(stderr, "failed: %s\n", result.error().front().message.c_str());
        std::exit(1);
    }
    return std::move(*result);
}
void must(const Result<void>& result) {
    if (!result) std::exit(1);
}
std::string text_of(const World& world) { return must(save_scene(world)); }

double time_once(const std::function<void()>& work) {
    const auto start = std::chrono::steady_clock::now();
    work();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

// `setup` is not timed.
void measure(const char* label, const std::function<void()>& work, const std::function<void()>& setup = {}) {
    std::array<double, kRuns> times{};
    for (double& t : times) {
        if (setup) setup();
        t = time_once(work);
    }
    std::ranges::sort(times);
    std::printf("%-34s %9.2f ms  (min %.2f, max %.2f)\n", label, times[kRuns / 2], times.front(), times.back());
}

World build() {
    World world;
    for (int g = 0; g < 100; ++g) {
        const EntityId group = must(world.create({Name{"group" + std::to_string(g)}, Transform{}}));
        for (int i = 0; i < 999; ++i) {
            must(world.create({Name{"item" + std::to_string(i)},
                               Transform{.position = {static_cast<float>(i), 0, static_cast<float>(g)}},
                               MeshRenderer{.mesh = "asset:pine", .material = "asset:bark"}},
                              group));
        }
    }
    return world;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 2) {  // a scene file instead: scene_bench village.scene
        std::string text = must(platform::read_file(argv[1]));
        World world = must(load_scene(text));
        std::printf("entities: %zu, file: %zu bytes, saved: %zu bytes\n", world.size(), text.size(), text_of(world).size());
        std::string out;
        measure("save", [&] { out = text_of(world); });
        measure("load what was saved", [&] { world = must(load_scene(out)); });
        return 0;
    }
    World world;
    measure("create 100k", [&] { world = build(); }, [&] { world = World(); });
    std::printf("entities: %zu\n", world.size());

    const std::array renderables{ComponentType::transform, ComponentType::mesh_renderer};
    std::size_t found = 0;
    measure("query (Transform, MeshRenderer)", [&] { found = world.query(renderables).size(); });
    measure("world_transforms (all)", [&] { found += world.world_transforms().size(); });
    measure("find_path x 100k", [&] {
        for (int i = 0; i < 100'000; ++i) found += world.find_path("/group50/item500").has_value();
    });

    std::string text;
    measure("save, records cached", [&] { text = text_of(world); });
    std::printf("scene file: %.1f MiB\n", static_cast<double>(text.size()) / (1 << 20));
    const auto file = std::filesystem::temp_directory_path() / "aether-bench.scene.json";
    measure("write file (atomic)", [&] { must(platform::write_file_atomic(file, text)); });
    measure("read file", [&] { text = must(platform::read_file(file)); });
    World loaded;
    measure("load (from string)", [&] { loaded = must(load_scene(text)); }, [&] { loaded = World(); });
    std::filesystem::remove(file);

    // A world with no cached records, as after a load or after every entity changed.
    World fresh;
    Snapshot base;
    const auto reload = [&] {
        base = Snapshot();
        fresh = must(load_scene(text));
    };
    measure("snapshot, nothing cached", [&] { base = fresh.snapshot(); }, reload);
    measure("save, nothing cached", [&] { found += text_of(fresh).size(); }, reload);
    Snapshot later;
    const auto edit = [&] {
        const auto ids = world.entities();
        for (std::size_t i = 0; i < ids.size(); i += 100) {
            must(world.set(ids[i], Transform{.position = {static_cast<float>(world.revision() % 1000), 1, 0}}));
        }
    };
    base = world.snapshot();
    measure("snapshot, 1% changed", [&] { later = world.snapshot(); }, edit);
    measure("diff, 1% changed", [&] { found += diff(base, later).changed.size(); });
    measure("restore, 1% changed", [&] { must(world.restore(base)); }, [&] {
        must(world.restore(base));
        edit();
    });
    measure("fork", [&] { fresh = world.fork(); }, [&] { fresh = World(); });
    measure("destroy all (by group)", [&] {
        for (const EntityId id : fresh.children({})) must(fresh.destroy(id));
    }, [&] { fresh = world.fork(); });
    std::printf("(checksum %zu)\n", found);
}
