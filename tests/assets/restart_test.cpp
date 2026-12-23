// A saved scene shows its models in a new process without anyone importing them.

#include <array>
#include <cstdio>
#include <cstdlib>
#include <thread>

#include "aether/nexus/engine.h"
#include "gltf_builder.h"

using namespace aether;
using test::json;
using namespace std::chrono_literals;

namespace {

std::string model() {
    test::Gltf g;
    Json image = Json::make_object();
    image.set("uri", "data:image/png;base64," + test::base64(test::png(64, 64, std::vector<std::uint8_t>(64 * 64 * 4, 90))));
    g.add("images", image);
    g.add("textures", json(R"({"source":0})"));
    g.add("materials", json(R"({"pbrMetallicRoughness":{"baseColorTexture":{"index":0}}})"));
    test::add_grid(g, test::grid(4), 0);
    return g.glb();
}

Json send(nexus::Engine& engine, std::string_view cmd, const std::string& args = "{}") {
    Json envelope = Json::make_object();
    envelope.set("cmd", cmd).set("args", json(args));
    return engine.handle(1, envelope);
}

std::string output(const std::string& command) {
    std::string out;
    if (FILE* pipe = ::popen((command + " 2>/dev/null").c_str(), "r")) {
        std::array<char, 4096> chunk{};
        while (const std::size_t n = std::fread(chunk.data(), 1, chunk.size(), pipe)) out.append(chunk.data(), n);
        ::pclose(pipe);
    }
    return out;
}

// `aether run --headless --scene`, as a process of its own.
struct Running {
    std::string project;
    Running(const std::filesystem::path& dir, const std::string& scene) : project(dir.string()) {
        // The alarm ends the engine even if this process is killed and the destructor never runs.
        const std::string start = "perl -e 'alarm 110; exec @ARGV' " + std::string(AETHER_EXE) + " run --headless --project '" + project + "' --scene " + scene + " >'" + project +
                                  "/engine.log' 2>&1 & echo $! >'" + project + "/engine.pid'";
        REQUIRE(std::system(start.c_str()) == 0);
    }
    Running(const Running&) = delete;
    Running& operator=(const Running&) = delete;
    ~Running() { (void)std::system(("kill $(cat '" + project + "/engine.pid')").c_str()); }
    Json call(const std::string& cmd, const std::string& args = "{}") const {
        const std::string text = output(std::string(AETHER_EXE) + " call " + cmd + " '" + args + "' --project '" + project + "'");
        auto parsed = parse_json(text);
        return parsed ? *parsed : Json::make_object();
    }
    // Until nothing is loading; the validation of the scene then.
    Json loaded() const {
        for (int i = 0; i < 1000; ++i) {
            const Json status = call("status");
            const Json* result = status.find("result");
            const Json* assets = result ? result->find("assets") : nullptr;
            if (assets && assets->find("pending")->as_number() == 0.0) return call("scene.validate");
            std::this_thread::sleep_for(20ms);
        }
        FAIL("the engine did not finish loading");
        return {};
    }
};

std::size_t issues(const Json& validated) { return validated.find("result")->find("issues")->as_array()->size(); }

}  // namespace

TEST_CASE("a saved scene shows its models after a restart, with and without the cooked cache; a deleted file is named") {
    test::TempDir dir;
    dir.write("models/a.glb", model());
    {
        nexus::Engine engine({.project = dir.path});
        send(engine, "assets.import", R"({"path":"models/a.glb"})");
        while (engine.next_wakeup()) {
            engine.advance(std::chrono::steady_clock::now());
            std::this_thread::sleep_for(2ms);
        }
        REQUIRE(send(engine, "assets.instantiate", R"({"asset":"models/a.glb"})").find("ok")->as_bool().value_or(false));
        REQUIRE(send(engine, "scene.save", R"({"path":"village.scene"})").find("ok")->as_bool().value_or(false));
    }
    const std::string part = R"({"asset":"models/a.glb#mesh/grid"})";
    for (const bool cached : {true, false}) {
        CAPTURE(cached);
        if (!cached) std::filesystem::rename(dir.path / ".aether/asset_cache", dir.path / ".aether/asset_cache_gone");
        const Running engine(dir.path, "village.scene");
        CHECK(issues(engine.loaded()) == 0);
        const Json seen = engine.call("assets.inspect", part);
        CHECK(*seen.find("result")->find("status")->as_string() == "ready");
    }
    std::filesystem::rename(dir.path / "models/a.glb", dir.path / "models/elsewhere");
    const Running engine(dir.path, "village.scene");
    const Json validated = engine.loaded();
    REQUIRE(issues(validated) > 0);
    const Json& first = (*validated.find("result")->find("issues")->as_array())[0];
    CHECK(*first.find("code")->as_string() == "asset_missing");
    CHECK(first.find("reference")->as_string()->starts_with("models/a.glb#"));
    CHECK(first.find("entity") != nullptr);
}

TEST_CASE("references that arrive by any command are loaded, but none from outside the project") {
    test::TempDir outside, dir;
    outside.write("secret.glb", model());
    dir.write("a.glb", model());
    std::filesystem::create_directory_symlink(outside.path, dir.path / "link");
    nexus::Engine engine({.project = dir.path});
    const auto set = [&](const std::string& path, const std::string& mesh) {
        const Json done = send(engine, "scene.apply", R"({"ops":[{"op":"create","path":")" + path + R"(","set":{"MeshRenderer":{"mesh":")" + mesh + R"("}}}]})");
        INFO(write_json(done));
        REQUIRE(done.find("ok")->as_bool().value_or(false));
    };
    set("/a", "a.glb#mesh/grid");
    set("/b", "../" + outside.path.filename().string() + "/secret.glb#mesh/grid");
    set("/c", "link/secret.glb#mesh/grid");
    set("/d", "gone.glb#mesh/grid");
    set("/e", "a.glb#mesh/no_such");
    while (engine.next_wakeup()) {
        engine.advance(std::chrono::steady_clock::now());
        std::this_thread::sleep_for(2ms);
    }
    const Json validated = send(engine, "scene.validate");
    CHECK(issues(validated) == 4);
    const Json found = send(engine, "assets.search", R"({"type":"model"})");
    std::vector<std::string> ready;
    for (const Json& each : *found.find("result")->find("assets")->as_array()) {
        if (*each.find("status")->as_string() == "ready") ready.push_back(*each.find("ref")->as_string());
    }
    CHECK(ready == std::vector<std::string>{"a.glb"});
}

TEST_CASE("import settings are still there after a restart, and references set inside a transaction are loaded") {
    test::TempDir dir;
    dir.write("a.glb", model());
    dir.write("b.glb", model());
    const auto width = [](const Json& inspected) {
        const Json& bounds = *inspected.find("result")->find("bounds");
        return *(*bounds.find("max")->as_array())[0].as_number() - *(*bounds.find("min")->as_array())[0].as_number();
    };
    double scaled = 0;
    {
        nexus::Engine engine({.project = dir.path});
        send(engine, "assets.import", R"({"path":"a.glb","scale":3})");
        // Not next_wakeup: an open transaction keeps that set until it expires.
        const auto settle = [&] {
            const auto busy = [&] {
                const Json found = send(engine, "assets.search");
                return found.find("result")->find("pending")->as_number() != 0.0 || found.find("result")->find("encoding")->as_number() != 0.0;
            };
            while (busy()) {
                engine.advance(std::chrono::steady_clock::now());
                std::this_thread::sleep_for(2ms);
            }
        };
        const auto ready = [&](const char* asset) {
            const Json seen = send(engine, "assets.inspect", std::string(R"({"asset":")") + asset + R"("})");
            const Json* result = seen.find("result");
            return result && *result->find("status")->as_string() == "ready";
        };
        const Json begun = send(engine, "txn.begin");
        const std::string txn = *begun.find("result")->find("txn")->as_string();
        Json envelope = Json::make_object();
        envelope.set("cmd", "scene.apply").set("txn", txn);
        envelope.set("args", json(R"({"ops":[{"op":"create","path":"/b","set":{"MeshRenderer":{"mesh":"b.glb#mesh/grid"}}}]})"));
        REQUIRE(engine.handle(1, envelope).find("ok")->as_bool().value_or(false));
        settle();
        CHECK(ready("b.glb"));
        REQUIRE(send(engine, "scene.apply", R"({"ops":[{"op":"create","path":"/a","set":{"MeshRenderer":{"mesh":"a.glb#mesh/grid"}}}]})").find("ok")->as_bool().value_or(false));
        settle();
        scaled = width(send(engine, "assets.inspect", R"({"asset":"a.glb"})"));
        REQUIRE(send(engine, "scene.save", R"({"path":"village.scene"})").find("ok")->as_bool().value_or(false));
    }
    CHECK(std::filesystem::exists(dir.path / "a.glb.import"));
    CHECK_FALSE(std::filesystem::exists(dir.path / "b.glb.import"));
    const Running engine(dir.path, "village.scene");
    CHECK(issues(engine.loaded()) == 0);
    CHECK(width(engine.call("assets.inspect", R"({"asset":"a.glb"})")) == doctest::Approx(scaled));
}
