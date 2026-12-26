// game.pick: players' files, which are untrusted.

#include <algorithm>
#include <chrono>
#include <cstring>
#include <format>
#include <limits>
#include <random>
#include <thread>

#include "../assets/gltf_builder.h"
#include "harness.h"

using namespace test;
namespace fs = std::filesystem;

namespace {

fs::path put(const fs::path& path, std::string_view content) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    REQUIRE(out.good());
    return path;
}

// A grid of 1 x 1 in the file's units, at `scale`, so that the node's transform counts.
std::string model(double scale = 1, float bump = 0.05f) {
    Gltf g;
    add_grid(g, grid(4, bump));
    Json node = (*g.doc.find("nodes")->as_array())[0];
    node.set("scale", Json(Json::Array{scale, scale, scale}));
    g.doc.set("nodes", Json(Json::Array{node}));
    g.doc.set("scenes", J(R"([{"nodes":[0]}])"));
    return g.glb();
}

struct Triangle {
    float normal[3], corners[3][3];
};

std::string binary_stl(const std::vector<Triangle>& triangles, std::uint32_t count, const char* header = "") {
    std::string out(80, '\0');
    out.replace(0, std::strlen(header), header);
    out.append(reinterpret_cast<const char*>(&count), 4);
    for (const Triangle& t : triangles) {
        out.append(reinterpret_cast<const char*>(&t), 48);
        out.append(2, '\0');
    }
    return out;
}

// 2 wide (x), 3 deep (y), 5 high (z), as a printer's file has it.
std::vector<Triangle> corner_of_a_box() {
    return {{{0, 0, -1}, {{0, 0, 0}, {0, 3, 0}, {2, 0, 0}}},
            {{0, -1, 0}, {{0, 0, 0}, {2, 0, 0}, {0, 0, 5}}},
            {{-1, 0, 0}, {{0, 0, 0}, {0, 0, 5}, {0, 3, 0}}},
            {{0.6f, 0.4f, 0.24f}, {{2, 0, 0}, {0, 3, 0}, {0, 0, 5}}}};
}

struct Player {
    Engine& engine;
    Caller call{engine};

    Json start(const char* kind = "model") { return call("game.pick", std::format(R"({{"kind":"{}"}})", kind)); }
    Json wait(std::uint64_t pick) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(120);
        for (;;) {
            engine.advance(std::chrono::steady_clock::now());
            Json seen = call("game.picked", std::format(R"({{"pick":{}}})", pick));
            REQUIRE_OK(seen);
            if (str(seen, "result.state") != "importing" || std::chrono::steady_clock::now() > until) return at(seen, "result");
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    Json choose(const fs::path& path, const char* kind = "model") {
        const Json started = start(kind);
        REQUIRE_OK(started);
        const auto pick = static_cast<std::uint64_t>(num(started, "result.pick"));
        Json args = J("{}");
        args.set("pick", pick).set("path", path.string());
        const Json chosen = call("game.choose", write_json(args));
        REQUIRE_OK(chosen);
        return wait(pick);
    }
};

// What lies in the folder of players' files, the cache left out.
std::vector<std::string> kept(const fs::path& data) {
    std::vector<std::string> out;
    std::error_code ec;
    for (fs::directory_iterator it(data / "saves" / ".files", ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file()) out.push_back(it->path().filename().string());
    std::ranges::sort(out);
    return out;
}

std::string issues(const Caller& call) {
    const Json checked = call("scene.validate");
    REQUIRE_OK(checked);
    return write_json(checked);
}

// A PNG that says it is 1 x 1 and whose data unpacks to some 64 MiB of zeros, from a file of well under 1 MiB.
std::string unpacking_png() {
    std::string z("\x78\x01", 2);
    std::uint32_t bits = 0;
    int held = 0;
    const auto put_bits = [&](std::uint32_t value, int count) {
        bits |= value << held;
        for (held += count; held >= 8; held -= 8, bits >>= 8) z += static_cast<char>(bits & 0xFF);
    };
    const auto code = [&](std::uint32_t value, int count) {  // Huffman codes go most significant bit first
        for (int i = count - 1; i >= 0; --i) put_bits(value >> i & 1, 1);
    };
    put_bits(1, 1);
    put_bits(1, 2);                                          // the last block, with the fixed codes
    code(0x30, 8);                                           // one zero,
    for (int i = 0; i < 260'000; ++i) code(0xC5, 8), code(0, 5);  // then 258 more, over and over
    code(0, 7);
    put_bits(0, 7);
    z.append(4, '\0');
    const auto chunk = [](const char* type, const std::string& data) {
        std::string out;
        for (int shift = 24; shift >= 0; shift -= 8) out += static_cast<char>(data.size() >> shift & 0xFF);
        return out + type + data + std::string(4, '\0');  // the decoder does not check the sums
    };
    return std::string("\x89PNG\r\n\x1a\n", 8) + chunk("IHDR", std::string("\0\0\0\1\0\0\0\1\x08\x06\0\0\0", 13)) + chunk("IDAT", z) + chunk("IEND", "");
}

}  // namespace

TEST_CASE("a picked model is an asset, under a name that holds at the next start") {
    TempDir project;
    const fs::path outside = project.path / "incoming";  // game.choose takes files of the project only
    const fs::path file = put(outside / "My Figure.glb", model(2));
    std::string asset, mesh;
    {
        Engine engine({.project = project.path});
        Player player{engine};
        const Json got = player.choose(file);
        REQUIRE_MESSAGE(str(got, "state") == "ready", write_json(got));
        CHECK(str(got, "name") == "My Figure");
        asset = str(got, "asset");
        CHECK(asset.starts_with("user:"));
        CHECK(asset.size() == 5 + 32 + 4);
        CHECK(asset.ends_with(".glb"));
        CHECK(str(got, "unit") == "m");
        CHECK(num(got, "triangles") == 32);
        CHECK(num(got, "bounds.max.0") == doctest::Approx(2));  // the node's scale is in it
        CHECK(num(got, "bounds.max.1") == doctest::Approx(2));
        mesh = str(got, "meshes.0");
        CHECK(mesh == asset + "#mesh/grid");
        CHECK(write_json(got).find(outside.filename().string()) == std::string::npos);  // no path for a script
        REQUIRE_OK(player.call("entity.create", std::format(R"({{"path":"/figure","set":{{"Transform":{{}},"MeshRenderer":{{"mesh":"{}"}}}}}})", mesh)));
        CHECK(issues(player.call).find("asset_missing") == std::string::npos);
        // The same content under another name is the same asset.
        CHECK(str(player.choose(put(outside / "copy.glb", model(2))), "asset") == asset);
        CHECK(str(player.choose(put(outside / "other.glb", model(3))), "asset") != asset);
        REQUIRE_OK(player.call("scene.save", R"({"path":"table.scene"})"));
    }
    fs::remove(file);
    Engine engine({.project = project.path});
    Player player{engine};
    const Json list = player.call("game.assets");
    REQUIRE_OK(list);
    CHECK(at(list, "result.assets").as_array()->size() == 2);
    CHECK(num(list, "result.bytes") > 0);
    REQUIRE_OK(player.call("scene.load", R"({"path":"table.scene"})"));
    for (int i = 0; i < 6000 && issues(player.call).find("asset_loading") != std::string::npos; ++i) {
        engine.advance(std::chrono::steady_clock::now());
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(issues(player.call).find("asset_") == std::string::npos);
    const Json found = player.call("assets.inspect", std::format(R"({{"asset":"{}"}})", mesh));
    REQUIRE_OK(found);
    CHECK(write_json(found).find("\"ready\"") != std::string::npos);

    // Removed: what names it shows nothing, and says so.
    const Json removed = player.call("game.forget", std::format(R"({{"asset":"{}"}})", asset));
    REQUIRE_OK(removed);
    CHECK(at(removed, "result.removed").as_bool().value_or(false));
    CHECK(kept(project.path).size() == 2);  // the other one and what says what it is
    CHECK(issues(player.call).find("asset_missing") != std::string::npos);
    const Json again = player.call("game.forget", std::format(R"({{"asset":"{}"}})", asset));
    REQUIRE_OK(again);
    CHECK_FALSE(at(again, "result.removed").as_bool().value_or(true));
}

TEST_CASE("a shipped game, which has no sources, takes players' files into its data folder") {
    TempDir project, data, cooked;
    const fs::path outside = project.path / "incoming";
    put(cooked.path / "index.json", "{}");
    Engine engine({.project = project.path, .data = data.path, .cooked = cooked.path});
    Player player{engine};
    const Json got = player.choose(put(outside / "a.glb", model()));
    REQUIRE_MESSAGE(str(got, "state") == "ready", write_json(got));
    CHECK(kept(data.path).size() == 2);
    CHECK_FALSE(fs::exists(project.path / "saves"));
    CHECK(fs::is_empty(cooked.path / "index.json") == false);
    CHECK(std::distance(fs::directory_iterator(cooked.path), fs::directory_iterator()) == 1);  // nothing written there
}

TEST_CASE("picked images, and what was made smaller is said") {
    TempDir project;
    const fs::path outside = project.path / "incoming";  // game.choose takes files of the project only
    Engine engine({.project = project.path});
    Player player{engine};
    const Json small = player.choose(put(outside / "portrait.png", png(8, 8, std::vector<std::uint8_t>(256, 200))), "image");
    REQUIRE_MESSAGE(str(small, "state") == "ready", write_json(small));
    CHECK(str(small, "asset").ends_with(".png"));
    CHECK(at(small, "notes").as_array()->empty());
    CHECK(at(small, "meshes").is_null());
    const Json large = player.choose(put(outside / "map.png", png(5000, 40, std::vector<std::uint8_t>(5000 * 40 * 4, 90))), "image");
    REQUIRE_MESSAGE(str(large, "state") == "ready", write_json(large));
    CHECK(str(large, "notes.0") == "an image of 5000x40 was reduced to 2500x20");
}

TEST_CASE("STL files, binary and text, have no unit and stand upright") {
    TempDir project;
    const fs::path outside = project.path / "incoming";  // game.choose takes files of the project only
    Engine engine({.project = project.path});
    Player player{engine};
    // "solid" in the header of a binary file says nothing.
    const Json binary = player.choose(put(outside / "a.stl", binary_stl(corner_of_a_box(), 4, "solid made by a CAD program, facet")));
    REQUIRE_MESSAGE(str(binary, "state") == "ready", write_json(binary));
    CHECK(str(binary, "unit") == "none");
    CHECK(str(binary, "asset").ends_with(".stl"));
    CHECK(num(binary, "triangles") == 4);
    CHECK(num(binary, "bounds.min.2") == doctest::Approx(-3));
    CHECK(num(binary, "bounds.max.0") == doctest::Approx(2));
    CHECK(num(binary, "bounds.max.1") == doctest::Approx(5));  // the file's z
    CHECK(num(binary, "bounds.max.2") == doctest::Approx(0));
    CHECK(str(binary, "meshes.0").ends_with("#mesh/model"));

    std::string text = "solid box\n";
    for (const Triangle& t : corner_of_a_box()) {
        text += std::format("  facet normal {} {} {}\r\n    outer loop\r\n", t.normal[0], t.normal[1], t.normal[2]);
        for (const auto& c : t.corners) text += std::format("      vertex {} {} {:e}\r\n", c[0], c[1], c[2]);
        text += "    endloop\n  endfacet\n";
    }
    text += "endsolid box\n";
    const Json ascii = player.choose(put(outside / "b.STL", text));
    REQUIRE_MESSAGE(str(ascii, "state") == "ready", write_json(ascii));
    CHECK(num(ascii, "triangles") == 4);
    CHECK(num(ascii, "bounds.max.1") == doctest::Approx(5));
}

TEST_CASE("what cannot be taken is refused with a reason, and nothing of it is kept") {
    TempDir project;
    const fs::path outside = project.path / "incoming";  // game.choose takes files of the project only
    Engine engine({.project = project.path});
    Player player{engine};
    const auto refused = [&](const fs::path& path, std::string_view why, const char* kind = "model") {
        const Json got = player.choose(path, kind);
        INFO(path.filename().string(), ": ", write_json(got));
        CHECK(str(got, "state") == "failed");
        CHECK(str(got, "error").find(why) != std::string::npos);
        // Only the file's own name is told.
        if (path != outside) CHECK(write_json(got).find(outside.filename().string()) == std::string::npos);
        CHECK(write_json(got).find(project.path.filename().string()) == std::string::npos);
        CHECK(kept(project.path).empty());
    };
    const auto file = [&](const char* name, std::string_view content) { return put(outside / name, content); };
    refused(outside / "not there.glb", "no such file");
    refused(outside, "no such file");
    refused(file("empty.glb", ""), "empty");
    {
        const fs::path large = file("large.glb", "glTF");
        fs::resize_file(large, (std::uintmax_t{512} << 20) + 1);
        refused(large, "at most 512 MiB");
    }
    refused(file("a.fbx", "Kaydara FBX Binary  "), "can't be used yet");
    refused(file("a.gif", "GIF89a......"), "can't be used yet", "image");
    refused(file("a.webp", std::string("RIFF\0\0\0\0WEBPVP8 ", 16)), "can't be used yet", "image");
    refused(file("a.txt", "hello"), "not a model or an image");
    refused(file("a.png", png(4, 4, std::vector<std::uint8_t>(64, 1))), "a model was asked for");
    refused(file("a.glb", model()), "an image was asked for", "image");
    refused(file("broken.png", "\x89PNG\r\n\x1a\nnothing"), "", "image");
    refused(file("cut.glb", model().substr(0, 200)), "");
    refused(file("garbage.glb", "glTF garbage that is long enough to have a header"), "");
    refused(file("not.gltf", "[1,2]"), "");

    // Other files: beside it, above it, anywhere.
    put(outside / "secret.bin", std::string(64, 's'));
    for (const char* uri : {"secret.bin", "../secret.bin", "/etc/hosts", "file:///etc/hosts", "%2e%2e/secret.bin"}) {
        Gltf g;
        add_grid(g, grid(1));
        CAPTURE(uri);
        refused(file("outside.gltf", g.text(uri)), "");
    }

    refused(file("none.stl", binary_stl({}, 0)), "no triangles");
    refused(file("short.stl", binary_stl(corner_of_a_box(), 400)), "ends before");
    refused(file("many.stl", binary_stl(corner_of_a_box(), 4'000'001)), "more than 4000000 triangles");
    refused(file("half.stl", "solid x\nfacet normal 0 0 1\nvertex 0 0 0\nvertex 1 0 0\n"), "complete triangles");
    refused(file("words.stl", "solid x\nfacet normal 0 0 1\nvertex a b c\n"), "three numbers");
    auto broken = corner_of_a_box();
    broken[1].corners[2][0] = std::numeric_limits<float>::quiet_NaN();
    refused(file("nan.stl", binary_stl(broken, 4)), "finite");
}

TEST_CASE("only one file is chosen at a time, and only a tool answers for the player") {
    TempDir project;
    const fs::path outside = project.path / "incoming";  // game.choose takes files of the project only
    Engine engine({.project = project.path});
    Player player{engine};
    REQUIRE_OK(player.start());
    CHECK(str(player.start("image"), "error.code") == "conflict");
    REQUIRE_OK(player.call("game.choose", R"({"pick":1,"cancel":true})"));
    CHECK(str(player.wait(1), "state") == "cancelled");
    CHECK_FALSE(ok(player.call("game.choose", R"({"pick":1,"cancel":true})")));
    CHECK_FALSE(ok(player.call("game.picked", R"({"pick":9})")));
    REQUIRE_OK(player.start());
    CHECK_FALSE(ok(player.call("game.choose", R"({"pick":2})")));
    CHECK_FALSE(ok(player.call("game.choose", R"({"pick":2,"cancel":true,"path":"a"})")));
    CHECK_FALSE(builtin_registry().find("game.choose")->game);
    for (const char* name : {"game.pick", "game.picked", "game.assets", "game.forget"}) CHECK(builtin_registry().find(name)->game);
    // A name is not a path.
    for (const char* asset : {"user:../../table.scene", "saves/a.sav", "user:", "user:0123456789abcdef0123456789abcdef.glb#mesh/x"}) {
        CAPTURE(asset);
        CHECK_FALSE(ok(player.call("game.forget", std::format(R"({{"asset":"{}"}})", asset))));
    }
    put(project.path / "table.scene", "keep");
    for (const char* reference : {"user:../../table.scene", "user:/etc/hosts", "user:0123456789abcdef0123456789abcdef.glb"}) {
        CAPTURE(reference);
        CHECK_FALSE(ok(player.call("assets.import", std::format(R"({{"path":"{}"}})", reference))));
    }
}

TEST_CASE("files named beforehand answer the picks in order, then picks are cancelled") {
    TempDir project;
    const fs::path outside = project.path / "incoming";  // game.choose takes files of the project only
    Engine engine({.project = project.path, .picks = {put(outside / "a.glb", model()), put(outside / "b.glb", model(2))}});
    Player player{engine};
    std::vector<std::string> names;
    for (int i = 0; i < 2; ++i) {
        const Json started = player.start();
        REQUIRE_OK(started);
        const Json got = player.wait(static_cast<std::uint64_t>(num(started, "result.pick")));
        CHECK(str(got, "state") == "ready");
        names.push_back(str(got, "name"));
    }
    CHECK(names == std::vector<std::string>{"a", "b"});
    const Json third = player.start();
    REQUIRE_OK(third);
    CHECK(str(player.wait(3), "state") == "cancelled");
}

TEST_CASE("a script picks a portrait and shows it, large ones made smaller") {
    TempDir project;
    const fs::path outside = project.path / "incoming";  // game.choose takes files of the project only
    put(project.path / "scripts/pick.ts", R"ts(
export default script({
  state: { pick: 0, asset: "" },
  update() {
    const s = this.state
    if (!s.pick) s.pick = aether.call("game.pick", { kind: "image" }).pick
    else if (!s.asset) {
      const seen = aether.call("game.picked", { pick: s.pick })
      if (seen.state === "ready") s.asset = seen.asset ?? ""
    }
  },
  ui() {
    return ui.box({ name: "panel" }, this.state.asset ? ui.image(this.state.asset, { name: "portrait" }) : false)
  },
})
)ts");
    const fs::path file = put(outside / "me.png", png(5000, 40, std::vector<std::uint8_t>(5000 * 40 * 4, 90)));
    Engine engine({.project = project.path, .picks = {file}});
    const Caller call{engine};
    REQUIRE_OK(call("entity.create", R"({"path":"/hud","set":{"Script":{"file":"scripts/pick.ts"}}})"));
    std::string tree;
    for (int i = 0; i < 600 && tree.find("\"portrait\"") == std::string::npos; ++i) {
        engine.advance(std::chrono::steady_clock::now());
        const Json stepped = call("sim.step");
        REQUIRE_OK(stepped);
        tree = write_json(call("ui.tree"));
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    INFO(tree);
    CHECK(tree.find("user:") != std::string::npos);
    CHECK(tree.find("1920.0,20.0]") != std::string::npos);  // stretched across, and as high as it is kept: half of 40
}

// A grid with a picture on it, so that damage also reaches an image inside a model.
std::string textured_model() {
    Gltf g;
    const std::string picture = png(16, 16, std::vector<std::uint8_t>(1024, 140));
    Json image = J(R"({"mimeType":"image/png"})");
    image.set("bufferView", g.view(picture.data(), picture.size()));
    g.add("images", std::move(image));
    g.add("textures", J(R"({"source":0})"));
    g.add("materials", J(R"({"pbrMetallicRoughness":{"baseColorTexture":{"index":0}}})"));
    add_grid(g, grid(4), 0, "grid", false);  // without normals: the importer makes them
    g.doc.set("scenes", J(R"([{"nodes":[0]}])"));
    return g.glb();
}

std::string jpg(int width, int height) {
    std::string out;
    const std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 3, 99);
    stbi_write_jpg_to_func(
        [](void* context, void* data, int size) {
            static_cast<std::string*>(context)->append(static_cast<const char*>(data), static_cast<std::size_t>(size));
        },
        &out, width, height, 3, pixels.data(), 85);
    return out;
}

TEST_CASE("a dialog's answer, from whatever thread, is taken up like a file named to a tool") {
    TempDir project;
    const fs::path outside = project.path / "incoming";  // game.choose takes files of the project only
    const fs::path file = put(outside / "figure.glb", model());
    std::vector<std::thread> threads;
    std::vector<bool> asked_for_image;
    Engine engine({.project = project.path});
    int answer = 0;
    engine.set_file_chooser([&](bool image, Engine::FileAnswer done) {
        asked_for_image.push_back(image);
        threads.emplace_back([&, n = answer++, done = std::move(done)] {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            if (n == 0) done(std::optional<fs::path>(file));
            if (n == 1) done(std::optional<fs::path>());
            if (n == 2) done(fail(ErrorCode::capability_missing, "no file dialog: none here"));
        });
    });
    Player player{engine};
    const auto settled = [&](const char* kind) {
        const Json started = player.start(kind);
        REQUIRE_OK(started);
        const auto pick = static_cast<std::uint64_t>(num(started, "result.pick"));
        Json seen;
        for (int i = 0; i < 5000; ++i) {
            seen = player.wait(pick);
            if (str(seen, "state") != "choosing") break;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return seen;
    };
    const Json got = settled("model");
    CHECK(str(got, "state") == "ready");
    CHECK(str(got, "name") == "figure");
    CHECK(str(settled("image"), "state") == "cancelled");
    const Json none = settled("model");
    CHECK(str(none, "state") == "failed");
    CHECK(str(none, "error") == "no file dialog: none here");
    CHECK(asked_for_image == std::vector<bool>{false, true, false});
    for (std::thread& t : threads) t.join();
}

// Longer: AETHER_FUZZ_SECONDS=60 gives each kind that long.
TEST_CASE("damaged files are answered, never more") {
    TempDir project;
    const fs::path outside = project.path / "incoming";  // game.choose takes files of the project only
    Engine engine({.project = project.path});
    Player player{engine};
    const std::string text_stl = "solid a\nfacet normal 0 0 1\nouter loop\nvertex 0 0 0\nvertex 1 0 0\nvertex 0 1 0\nendloop\nendfacet\nendsolid\n";
    const std::vector<std::pair<const char*, std::vector<std::string>>> kinds{
        {"a.glb", {model(), textured_model()}}, {"a.stl", {binary_stl(corner_of_a_box(), 4), text_stl}},
        {"a.png", {png(16, 16, std::vector<std::uint8_t>(1024, 77))}}, {"a.jpg", {jpg(24, 16)}}};
    const char* seconds = std::getenv("AETHER_FUZZ_SECONDS");
    std::mt19937 random(1);
    for (const auto& [name, seeds] : kinds) {
        const auto until = std::chrono::steady_clock::now() + (seconds ? std::chrono::milliseconds(std::atoi(seconds) * 1000) : std::chrono::milliseconds(1500));
        const bool image = std::string_view(name).ends_with("png") || std::string_view(name).ends_with("jpg");
        std::size_t runs = 0, ready = 0;
        while (std::chrono::steady_clock::now() < until) {
            std::string bytes = seeds[runs++ % seeds.size()];
            for (int changes = 1 + static_cast<int>(random() % 6); changes > 0 && !bytes.empty(); --changes) {
                const std::size_t at_ = random() % bytes.size();
                switch (random() % 5) {
                    case 0: bytes[at_] = static_cast<char>(random()); break;
                    case 1: bytes.resize(at_); break;
                    case 2: bytes.insert(at_, bytes.substr(random() % bytes.size(), random() % 64)); break;
                    case 3: bytes.erase(at_, 1 + random() % 32); break;
                    default: {
                        const std::uint32_t large = random() % 2 ? 0xFFFFFFFFu : random();
                        bytes.replace(at_, std::min<std::size_t>(4, bytes.size() - at_), reinterpret_cast<const char*>(&large), 4);
                    }
                }
            }
            const Json got = player.choose(put(outside / name, bytes), image ? "image" : "model");
            const std::string state = str(got, "state");
            INFO("run ", runs, ": ", write_json(got));
            REQUIRE((state == "ready" || state == "failed"));
            if (state == "failed") {
                REQUIRE_FALSE(str(got, "error").empty());
            } else {
                ++ready;
                REQUIRE_OK(player.call("game.forget", std::format(R"({{"asset":"{}"}})", str(got, "asset"))));
            }
            REQUIRE(kept(project.path).empty());
    }
        MESSAGE(std::string(name), ": ", runs, " damaged files, ", ready, " of them still usable");
    }
}

TEST_CASE("small files that ask for much are refused, and what is kept can be listed and removed") {
    TempDir project;
    const fs::path outside = project.path / "incoming";  // game.choose takes files of the project only
    Engine engine({.project = project.path});
    Player player{engine};
    const Json bomb = player.choose(put(outside / "bomb.png", unpacking_png()), "image");
    CHECK_MESSAGE(str(bomb, "state") == "failed", write_json(bomb));
    // An accessor without data costs nothing and claims what it likes.
    const Json strip = player.choose(put(outside / "strip.gltf",
        R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
        R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1,"mode":5}]}],)"
        R"("accessors":[{"componentType":5126,"count":1,"type":"VEC3","min":[0,0,0],"max":[0,0,0]},)"
        R"({"componentType":5125,"count":268435453,"type":"SCALAR"}]})"));
    CHECK_MESSAGE(str(strip, "error").find("triangles") != std::string::npos, write_json(strip));
    CHECK(kept(project.path).empty());

    Gltf g;
    add_grid(g, grid(2, 0.05f));
    g.doc.set("materials", Json(Json::Array(3000, J("{}"))));
    std::string odd = "a";
    for (int i = 0; i < 80; ++i) odd += "\xC3\xA9";
    g.doc.set("extensionsUsed", Json(Json::Array{Json(odd)}));
    const Json many = player.choose(put(outside / "many.glb", g.glb()));
    REQUIRE_MESSAGE(str(many, "state") == "ready", write_json(many).substr(0, 500));
    CHECK(at(many, "materials").as_array()->size() == 1000);
    CHECK(write_json(at(many, "notes")).find("only 1000") != std::string::npos);
}

TEST_CASE("a link in the folder of players' files is not written through, and a removed picture leaves nothing cooked") {
    TempDir project;
    const fs::path outside = project.path / "incoming";  // game.choose takes files of the project only
    const std::string stl = binary_stl(corner_of_a_box(), 4);
    const fs::path victim = put(outside / "victim.txt", "mine");
    const fs::path folder = project.path / "saves" / ".files";
    fs::create_directories(folder);
    std::string id;  // its name, as a pick elsewhere gives it
    {
        TempDir elsewhere;
        Engine engine({.project = elsewhere.path});
        id = str(Player{engine}.choose(put(elsewhere.path / "first.stl", stl)), "asset").substr(5);
    }
    fs::create_symlink(victim, folder / id);
    Engine engine({.project = project.path});
    Player player{engine};
    const Json got = player.choose(put(outside / "a.stl", stl));
    REQUIRE_MESSAGE(str(got, "state") == "ready", write_json(got));
    std::ifstream in(victim);
    CHECK(std::string(std::istreambuf_iterator<char>(in), {}) == "mine");
    CHECK_FALSE(fs::is_symlink(fs::symlink_status(folder / id)));

    const Json picture = player.choose(put(outside / "p.png", png(8, 8, std::vector<std::uint8_t>(256, 200))), "image");
    REQUIRE_MESSAGE(str(picture, "state") == "ready", write_json(picture));
    REQUIRE_OK(player.call("game.forget", std::format(R"({{"asset":"{}"}})", str(picture, "asset"))));
    for (const auto& entry : fs::directory_iterator(project.path / ".aether" / "files_cache")) CHECK(entry.path().extension() != ".aetex");
}

TEST_CASE("a tool chooses within the project only, as assets.import does") {
    TempDir project, elsewhere;
    Engine engine({.project = project.path});
    Player player{engine};
    const fs::path file = put(elsewhere.path / "a.glb", model());
    const Json started = player.start();
    REQUIRE_OK(started);
    Json args = J("{}");
    args.set("pick", static_cast<std::uint64_t>(num(started, "result.pick"))).set("path", file.string());
    CHECK_FALSE(at(player.call("game.choose", write_json(args)), "ok").as_bool().value_or(true));
    fs::create_symlink(file, project.path / "sneaky.glb");
    args.set("path", "sneaky.glb");
    CHECK_FALSE(at(player.call("game.choose", write_json(args)), "ok").as_bool().value_or(true));
    CHECK(kept(project.path).empty());
}

TEST_CASE("links in a folder of players' files that came from somebody are not followed") {
    TempDir project, elsewhere;
    const fs::path outside = project.path / "incoming";
    const std::string stl = binary_stl(corner_of_a_box(), 4);
    std::string id;
    {
        TempDir other;
        Engine engine({.project = other.path});
        id = str(Player{engine}.choose(put(other.path / "first.stl", stl)), "asset").substr(5);
    }
    const fs::path folder = project.path / "saves" / ".files";
    const fs::path victim = put(elsewhere.path / "victim.txt", "mine");
    const auto whole = [&] {
        std::ifstream in(victim);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    SUBCASE("in the place of what says what a file is") {
        fs::create_directories(folder);
        fs::create_symlink(victim, folder / (id + ".json"));
        Engine engine({.project = project.path});
        Player player{engine};
        const Json got = player.choose(put(outside / "a.stl", stl));
        CHECK_MESSAGE(str(got, "state") == "ready", write_json(got));
        CHECK_FALSE(fs::is_symlink(fs::symlink_status(folder / (id + ".json"))));
    }
    SUBCASE("the folder itself") {
        fs::create_directories(folder.parent_path());
        fs::create_directories(project.path / "innocent");
        fs::create_directory_symlink(project.path / "innocent", folder);
        Engine engine({.project = project.path});
        Player player{engine};
        const Json started = player.start();
        CHECK_MESSAGE(write_json(started).find("is a link") != std::string::npos, write_json(started));
        CHECK(fs::is_empty(project.path / "innocent"));
    }
    SUBCASE("the folder of cooked forms") {
        fs::create_directories(folder);
        fs::create_directories(elsewhere.path / "theirs");
        put(elsewhere.path / "theirs" / "keep.aecook", "theirs");
        fs::create_directories(project.path / ".aether");
        fs::create_directory_symlink(elsewhere.path / "theirs", project.path / ".aether" / "files_cache");
        Engine engine({.project = project.path});
        Player player{engine};
        const Json got = player.choose(put(outside / "a.stl", stl));
        CHECK_MESSAGE(str(got, "state") == "failed", write_json(got));
        CHECK(std::distance(fs::directory_iterator(elsewhere.path / "theirs"), fs::directory_iterator()) == 1);
    }
    CHECK(whole() == "mine");
}

TEST_CASE("the limits count what is on the disk, and what a killed run left goes") {
    TempDir project;
    const fs::path outside = project.path / "incoming", folder = project.path / "saves" / ".files";
    const std::string orphan = std::string(32, 'a') + ".glb";
    put(folder / orphan, "x");
    fs::resize_file(folder / orphan, std::uintmax_t{4} << 30);  // takes no room on the disk
    Engine engine({.project = project.path});
    Player player{engine};
    const Json full = player.choose(put(outside / "a.glb", model()));
    CHECK_MESSAGE(str(full, "error").find("together") != std::string::npos, write_json(full));
    const auto old = fs::file_time_type::clock::now() - std::chrono::hours(2);
    put(folder / ".aether-killed", "half");
    for (const fs::path& left : {folder / orphan, folder / ".aether-killed"}) fs::last_write_time(left, old);
    Engine next({.project = project.path});
    Player again{next};
    const Json got = again.choose(outside / "a.glb");
    CHECK_MESSAGE(str(got, "state") == "ready", write_json(got));
    CHECK(kept(project.path).size() == 2);
}

TEST_CASE("a file that was kept before stays when it cannot be read this time") {
    TempDir project;
    const fs::path outside = project.path / "incoming", folder = project.path / "saves" / ".files";
    const fs::path file = put(outside / "a.glb", model());
    std::string id;
    {
        Engine engine({.project = project.path});
        id = str(Player{engine}.choose(file), "asset").substr(5);
    }
    put(folder / id, "no longer what it was");
    fs::remove_all(project.path / ".aether" / "files_cache");
    Engine engine({.project = project.path});
    const Json got = Player{engine}.choose(file);
    CHECK_MESSAGE(str(got, "state") == "failed", write_json(got));
    CHECK(kept(project.path).size() == 2);
}

TEST_CASE("quitting does not wait for an import to finish") {
    TempDir project, other;
    Gltf g;
    add_grid(g, grid(500, 0.3f));  // half a million triangles
    const fs::path file = put(project.path / "large.glb", g.glb());
    // How long the whole import takes here and now: a limit in seconds alone fails on a busy machine, though nothing is wrong.
    double whole = 0;
    {
        Engine engine({.project = other.path});
        const fs::path same = put(other.path / "large.glb", g.glb());
        const auto begun = std::chrono::steady_clock::now();
        const Json got = Player{engine}.choose(same);
        whole = std::chrono::duration<double>(std::chrono::steady_clock::now() - begun).count();
        REQUIRE_MESSAGE(str(got, "state") == "ready", write_json(got));
    }
    auto engine = std::make_unique<Engine>(EngineOptions{.project = project.path});
    Player player{*engine};
    const Json started = player.start();
    Json args = J("{}");
    args.set("pick", static_cast<std::uint64_t>(num(started, "result.pick"))).set("path", file.string());
    REQUIRE_OK(player.call("game.choose", write_json(args)));
    for (int i = 0; i < 100; ++i) {
        engine->advance(std::chrono::steady_clock::now());
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const auto before = std::chrono::steady_clock::now();
    engine.reset();
    const double waited = std::chrono::duration<double>(std::chrono::steady_clock::now() - before).count();
    MESSAGE("waited ", waited, " s; the whole import takes ", whole, " s");
    CHECK(waited < std::max(whole / 2, 0.25));
}

TEST_CASE("a mesh too large to collide with whole gets a coarser detail level, and says so") {
    TempDir project;
    Gltf g;
    add_grid(g, grid(400, 0.3f));  // 320,000 triangles
    put(project.path / "large.glb", g.glb());
    Engine engine({.project = project.path});
    Player player{engine};
    REQUIRE_OK(player.call("assets.import", R"({"path":"large.glb"})"));
    for (int i = 0; i < 6000 && write_json(player.call("assets.inspect", R"({"asset":"large.glb#mesh/grid"})")).find("\"ready\"") == std::string::npos; ++i) {
        engine.advance(std::chrono::steady_clock::now());
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    REQUIRE_OK(player.call("entity.create", R"({"path":"/m","set":{"Transform":{},"Collider":{"shape":"mesh","mesh":"large.glb#mesh/grid"},"RigidBody":{}}})"));
    REQUIRE_OK(player.call("sim.step", R"({"ticks":1})"));
    const Json said = player.call("log.query", R"({"level":"warn"})");
    CHECK_MESSAGE(write_json(said).find("detail level 1 of the model") != std::string::npos, write_json(said).substr(0, 600));
}

TEST_CASE("a JPEG with very many scans is refused before it is decoded") {
    TempDir project;
    std::string bytes = jpg(64, 64);
    std::string scans;
    for (int i = 0; i < 200; ++i) scans.append("\xFF\xDA\x00\x08\x01\x01\x00\x00\x3F\x00", 10);
    bytes.insert(bytes.size() - 2, scans);
    Engine engine({.project = project.path});
    const Json got = Player{engine}.choose(put(project.path / "incoming" / "many.jpg", bytes), "image");
    CHECK_MESSAGE(str(got, "error").find("scans") != std::string::npos, write_json(got));
    CHECK(kept(project.path).empty());
}
