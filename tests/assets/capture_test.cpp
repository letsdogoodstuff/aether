// Pictures taken while textures are previews or not yet compressed: they wait, or they say so.

#include <fstream>
#include <iterator>
#include <thread>

#include "aether/nexus/engine.h"
#include "gltf_builder.h"

using namespace aether;
using test::json;

namespace {

// A grid with a noisy texture, so that compression changes the picture. `variants` samples it that many ways.
std::string model(int size, int variants, std::uint32_t seed) {
    test::Gltf g;
    std::vector<std::uint8_t> texels(static_cast<std::size_t>(size) * static_cast<std::size_t>(size) * 4, 255);
    for (std::size_t i = 0; i < texels.size(); i += 4) {
        seed = seed * 1664525 + 1013904223;
        if (size <= 1024) texels[i] = static_cast<std::uint8_t>(seed >> 24), texels[i + 1] = static_cast<std::uint8_t>(seed >> 16);
    }
    Json image = Json::make_object();
    image.set("uri", "data:image/png;base64," + test::base64(test::png(size, size, texels)));
    g.add("images", image);
    const char* wraps[] = {"10497", "33071", "33648"};
    for (int i = 0; i < variants; ++i) {
        g.add("samplers", json(std::string(R"({"wrapS":)") + wraps[i] + "}"));
        g.add("textures", json(R"({"source":0,"sampler":)" + std::to_string(i) + "}"));
    }
    const char* slots[] = {R"("pbrMetallicRoughness":{"baseColorTexture":{"index":0}})", R"("emissiveTexture":{"index":1},"emissiveFactor":[0,0,0.1])",
                           R"("occlusionTexture":{"index":2})"};
    // Glowing with its texture, so that the picture shows the texels without a light.
    std::string material = variants == 1 ? std::string(R"("emissiveTexture":{"index":0},"emissiveFactor":[1,1,1])") : std::string(slots[0]);
    for (int i = 1; i < variants; ++i) material += std::string(",") + slots[i];
    g.add("materials", json("{" + material + "}"));
    test::add_grid(g, test::grid(8), 0);
    return g.glb();
}

struct Client {
    nexus::Engine& engine;
    Json operator()(std::string_view cmd, const std::string& args = "{}") const {
        Json envelope = Json::make_object();
        envelope.set("cmd", cmd).set("args", json(args));
        const Json reply = engine.handle(1, envelope);
        INFO(write_json(reply));
        REQUIRE(reply.find("ok")->as_bool().value_or(false));
        return reply;
    }
};

double number(const Json& reply, std::string_view key) { return reply.find("result")->find(key)->as_number().value_or(-1); }

// The paths of the textures_incomplete warning; empty if there is none.
std::vector<std::string> incomplete(const Json& reply) {
    std::vector<std::string> out;
    for (const Json& warning : *reply.find("warnings")->as_array()) {
        if (*warning.find("code")->as_string() != "textures_incomplete") continue;
        for (const Json& path : *warning.find("paths")->as_array()) out.push_back(*path.as_string());
    }
    return out;
}

std::string picture(const Json& reply) {
    const std::string path = *(*reply.find("result")->find("images")->as_array())[0].find("path")->as_string();
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

// Imports the files, ticks until they are in (not until their textures are final) and places them in a row.
void place(nexus::Engine& engine, const std::vector<std::string>& files) {
    const Client call{engine};
    for (const std::string& file : files) call("assets.import", R"({"path":")" + file + R"("})");
    while (number(call("assets.search"), "pending") != 0) {
        engine.advance(std::chrono::steady_clock::now());
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    for (std::size_t i = 0; i < files.size(); ++i) {
        call("assets.instantiate", R"({"asset":")" + files[i] + R"(","position":[)" + std::to_string(1.2 * static_cast<double>(i)) + ",0,0]}");
    }
}

constexpr const char* kShot = R"("width":320,"height":180,"frames":2,"view":{},"exposure":10)";
std::string shot(const std::string& more = "") { return std::string("{") + kShot + more + "}"; }

}  // namespace

TEST_CASE("a capture right after importing waits for the final textures, or says that they were not") {
    test::TempDir dir;
    std::vector<std::string> files;
    for (int i = 0; i < 5; ++i) {
        files.push_back("m" + std::to_string(i) + ".glb");
        dir.write(files.back(), model(512, 1, static_cast<std::uint32_t>(i + 1)));
    }
    nexus::Engine engine({.project = dir.path});
    const Client call{engine};
    place(engine, files);

    // Encodes are applied only at ticks, so none has been yet.
    const Json early = call("capture", shot(R"(,"wait_for_assets":false)"));
    CHECK(incomplete(early) == files);
    const Json waited = call("capture", shot());
    CHECK(incomplete(waited).empty());
    CHECK(number(call("assets.search"), "encoding") == 0);
    const Json later = call("capture", shot());
    CHECK(incomplete(later).empty());
    CHECK_FALSE(picture(waited).empty());
    CHECK(picture(waited) == picture(later));
    CHECK(picture(early) != picture(later));
}

TEST_CASE("a model whose textures never become final ends in the warning after the limit") {
    test::TempDir dir;
    dir.write("big.glb", model(4096, 3, 1));   // held at full size, over the limit alone
    dir.write("late.glb", model(1024, 1, 2));  // so this one is a preview
    nexus::Engine engine({.project = dir.path});
    const Client call{engine};
    place(engine, {"big.glb", "late.glb"});
    CHECK(number(call("assets.search"), "previews") == 1);
    // Its full textures can now never be made.
    std::filesystem::remove(dir.path / "late.glb");

    const auto start = std::chrono::steady_clock::now();
    const Json taken = call("capture", shot(R"(,"wait_limit_s":20)"));
    CHECK(std::chrono::steady_clock::now() - start >= std::chrono::seconds(20));
    CHECK(incomplete(taken) == std::vector<std::string>{"late.glb"});
    CHECK(number(call("assets.search"), "previews") == 1);

    const Json film = call("capture.video", R"({"width":64,"height":64,"seconds":0.1,"fps":10,"realtime":false,"frames":1,"view":{},"wait_limit_s":0.2})");
    CHECK(incomplete(film) == std::vector<std::string>{"late.glb"});
}
