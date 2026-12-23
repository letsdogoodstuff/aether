// The look that a user gets without settings: pictures of whole scenes in both modes, through a real engine process, held
// against stored ones. Nothing here may set anything but the mode. If the look was meant to change, run this with
// AETHER_UPDATE_REFERENCES=1, look at tests/render/references/default/, and store the new pictures with the change.
//
// Missing: the village at night in radiance mode. It differs by 2 of 255 from run to run, however many pictures are averaged,
// because the glass of its lamps gives eleven times the light of the lamps themselves and rays find it by chance. It comes in,
// with the same limits as the others, once Material.emissive_lights and the sampling of small emitters are there.
//
// Two stored pictures show known faults, not the look that is wanted; store them anew when these are mended:
// - window_room_fast: blotches on the walls and the floor.
// - emissive_room_fast: black but for its lamps, because glowing surfaces give no light in fast mode yet.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <vector>

#include "../nexus/process.h"
#include "aether/platform/files.h"
#include "gpu.h"

using namespace test;

namespace {

struct Difference {
    double mean = 0;    // of all channels, of 255
    double bias = 0;    // the same with its sign: brighter or darker
    double share = 0;   // of channels that differ by more than 12
};
struct Scene {
    const char* name;
    const char* file;   // under default_look/; null: what a new project starts with
    const char* edits;  // for scene.apply
    const char* view;   // of the capture; null: the scene's camera
    // How far traced light may be off; none: there is no picture in radiance mode.
    std::optional<Difference> radiance = Difference{1, 0.6, 0.005};
};
constexpr const char* kThings = R"({"ops":[
    {"op":"create","path":"/box","set":{"MeshRenderer":{"mesh":"asset:box"},"Transform":{"position":[-1.4,0.5,0]},"Material":{"base_color":{"srgb":"#c8402f"},"roughness":0.6}}},
    {"op":"create","path":"/ball","set":{"MeshRenderer":{"mesh":"asset:sphere"},"Transform":{"position":[0,0.5,0]},"Material":{"base_color":[0.9,0.9,0.9],"roughness":0.4}}},
    {"op":"create","path":"/post","set":{"MeshRenderer":{"mesh":"asset:cylinder"},"Transform":{"position":[1.4,0.5,0]},"Material":{"base_color":{"srgb":"#d9a441"},"metallic":1,"roughness":0.25}}}]})";
const Scene kScenes[] = {
    {"new", nullptr, kThings, nullptr},
    {"window_room", "window_room.scene", nullptr, R"({"position":[4.7,1.65,3.8],"look_at":[1.6,0.85,1.1],"fov_y":{"deg":66}})"},
    {"emissive_room", "emissive_room.scene", nullptr, R"({"position":[4.6,1.65,3.75],"look_at":[1.8,0.85,0.9],"fov_y":{"deg":62}})", Difference{1.3, 1.2, 0.005}},  // all its light is traced
    {"village_day", "village.scene", nullptr, nullptr},
    {"village_night", "village.scene", R"({"ops":[{"op":"patch","entity":"/sun","patch":{"Transform":{"rotation":{"deg":[8,-52,0]}}}}]})", nullptr, std::nullopt},
};

Difference compare(const render::Pixels& a, const render::Pixels& b) {
    Difference out;
    const double n = static_cast<double>(a.rgba.size()) * 3 / 4;
    for (std::size_t i = 0; i < a.rgba.size(); ++i) {
        const int d = int{a.rgba[i]} - int{b.rgba[i]};
        out.mean += std::abs(d) / n;
        out.bias += d / n;
        out.share += std::abs(d) > 12 ? 1 / n : 0;
    }
    return out;
}

}  // namespace

TEST_CASE("the default look stays as it was") {
    const auto began = std::chrono::steady_clock::now();
    const std::filesystem::path stored = std::filesystem::path(AETHER_TEST_REFERENCE_DIR) / "default", seen = std::filesystem::path(AETHER_TEST_OUTPUT_DIR) / "default";
    std::filesystem::create_directories(seen);
    TempDir dir;
    for (const Scene& s : kScenes)
        if (s.file != nullptr) std::filesystem::copy_file(std::filesystem::path(AETHER_TEST_REFERENCE_DIR).parent_path() / "default_look" / s.file, dir.path / s.file, std::filesystem::copy_options::overwrite_existing);
    const std::string socket = (dir.path / "s").string();
    Process engine({AETHER_EXE, "run", "--headless", "--empty", "--project", dir.path.string(), "--socket", socket});
    for (int i = 0; i < 1000 && !Client::connect(socket); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    Rpc rpc(socket);
    for (const Scene& s : kScenes) {
        if (s.file != nullptr) REQUIRE_OK(rpc("scene.load", std::format(R"({{"path":"{}","discard":true}})", s.file)));
        else REQUIRE_OK(rpc("scene.new", R"({"content":"default","discard":true})"));
        if (s.edits != nullptr) REQUIRE_OK(rpc("scene.apply", s.edits));
        for (const char* mode : {"fast", "radiance"}) {
            if (std::string_view(mode) == "radiance" && !s.radiance) continue;
            const std::string name = std::format("{}_{}", s.name, mode);
            CAPTURE(name);
            // Traced light needs more pictures until its noise does not show.
            const int frames = std::string_view(mode) == "fast" ? 16 : 192;
            const Json reply = rpc("capture", std::format(R"({{"width":320,"height":180,"frames":{},"name":"{}","settings":{{"mode":"{}"}}{}}})", frames, name, mode,
                                                          s.view != nullptr ? std::format(R"(,"exposure":"auto","view":{})", s.view) : std::string()));
            // A GPU without ray tracing has no radiance mode, and lights fast mode in another way.
            if (str(reply, "error.code") == "capability_missing") return;
            REQUIRE_OK(reply);
            CHECK(num(reply, "result.nan_pixels") == 0);
            const std::filesystem::path picture = str(reply, "result.images.0.path");
            const render::Pixels now = decode_png(ok(platform::read_file(picture.is_absolute() ? picture : dir.path / picture)));
            std::filesystem::copy_file(picture.is_absolute() ? picture : dir.path / picture, seen / (name + ".png"), std::filesystem::copy_options::overwrite_existing);
            if (std::getenv("AETHER_UPDATE_REFERENCES")) {
                std::filesystem::create_directories(stored);
                std::filesystem::copy_file(seen / (name + ".png"), stored / (name + ".png"), std::filesystem::copy_options::overwrite_existing);
                MESSAGE("wrote ", (stored / (name + ".png")).string());
                continue;
            }
            const render::Pixels then = decode_png(ok(platform::read_file(stored / (name + ".png"))));
            REQUIRE(now.rgba.size() == then.rgba.size());
            const Difference d = compare(now, then);
            MESSAGE(name, ": mean difference ", d.mean, ", brighter by ", d.bias, ", more than 12 of 255 in ", d.share * 100, " %, EV100 ", num(reply, "result.exposure.ev100"));
            // Fast mode is the same to the byte on one machine; the limits leave room for another GPU.
            const Difference most = std::string_view(mode) == "fast" ? Difference{1, 0.6, 0.005} : *s.radiance;
            CHECK(d.mean < most.mean);
            CHECK(std::fabs(d.bias) < most.bias);
            CHECK(d.share < most.share);
        }
    }
    MESSAGE("took ", std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count(), " s");
}
