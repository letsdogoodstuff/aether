// Pictures through the real `aether mcp` process and the engine it starts: what an AI client gets.
#include <algorithm>
#include <chrono>
#include <format>
#include <fstream>
#include <iterator>

#include "../nexus/process.h"
#include "support.h"

using namespace test;
using namespace std::chrono_literals;

namespace {

struct Session {
    TempDir dir;
    Process bridge{{AETHER_EXE, "mcp", "--empty", "--socket", (dir.path / "s").string(), "--project", dir.path.string(), "--session", "eye"}};
    int next = 1;
    std::vector<int> answered;

    Session() {
        bridge.exchange(R"({"jsonrpc":"2.0","id":0,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"t","version":"1"}}})");
        bridge.write_line(R"({"jsonrpc":"2.0","method":"notifications/initialized"})");
        tool("aether_apply", R"({"ops":[
            {"op":"create","path":"/sun","set":{"DirectionalLight":{"lux":100000},"Transform":{"rotation":{"deg":[-50,-30,0]}}}},
            {"op":"create","path":"/sky","set":{"SkyLight":{}}},
            {"op":"create","path":"/ground","set":{"MeshRenderer":{"mesh":"asset:plane"},"Transform":{"scale":[30,1,30]}}},
            {"op":"create","path":"/ball","set":{"MeshRenderer":{"mesh":"asset:sphere"},"Transform":{"position":[0,0.5,0]},"Material":{"base_color":[0.8,0.1,0.1]}}},
            {"op":"create","path":"/cam","set":{"Camera":{"manual_exposure":true,"exposure_ev100":14},"Transform":{"position":[0,1,5]}}}]})");
    }
    // Whether videos can be written here. Numbered images always can.
    bool videos() {
        const Json r = Rpc(dir.path / "s")("capture.video", R"({"camera":"/cam","width":64,"height":64,"seconds":0.1,"fps":10,"frames":1})");
        return str(r, "error.code") != "capability_missing";
    }
    ~Session() {
        if (auto client = Client::connect(dir.path / "s")) {
            Rpc rpc(dir.path / "s");
            if (const auto pid = static_cast<long>(num(rpc("status"), "result.pid")); pid > 1) test::kill(pid);
        }
    }
    int post(std::string_view name, std::string_view args) {
        bridge.write_line(std::format(R"({{"jsonrpc":"2.0","id":{},"method":"tools/call","params":{{"name":"{}","arguments":{}}}}})", next, name, write_json(J(args))));
        return next++;
    }
    // Replies may come in any order, with notifications between them.
    Json reply(int id) {
        for (;;) {
            const std::string line = bridge.read_line();
            REQUIRE_MESSAGE(!line.empty(), "no reply to " << id);
            Json m = J(line);
            if (const Json* i = m.find("id"); i && i->as_number()) answered.push_back(static_cast<int>(*i->as_number()));
            if (const Json* i = m.find("id"); i && i->as_number() == id) return m;
        }
    }
    Json tool(std::string_view name, std::string_view args, bool works = true) {
        const Json r = reply(post(name, args));
        const Json* error = r.find("result") ? r.find("result")->find("isError") : nullptr;
        REQUIRE_MESSAGE((error && error->as_bool() == !works), write_json(r).substr(0, 1500));
        return *r.find("result");
    }
};

const Json& content(const Json& result) { return *result.find("structuredContent")->find("result"); }

bool is_png(const std::filesystem::path& path) {
    std::ifstream f(path, std::ios::binary);
    std::array<char, 8> head{};
    return f.read(head.data(), 8) && std::string_view(head.data(), 8) == "\x89PNG\r\n\x1a\n";
}

}  // namespace

TEST_CASE("aether_capture returns the picture and a true account of it, in both modes") {
    Session s;
    for (const std::string mode : {"fast", "radiance", "fast"}) {
        const Json r = s.tool("aether_capture", std::format(R"({{"camera":"/cam","width":320,"height":180,"frames":8,"settings":{{"mode":"{}"}}}})", mode));
        const Json& c = content(r);
        CHECK(*c.find("mode")->as_string() == mode);
        CHECK(*c.find("settings")->find("mode")->as_string() == mode);
        CHECK(c.find("indirect_light")->as_string()->contains("not global illumination") == (mode == "fast"));
        CHECK((num(c, "frames_before") > 0) == (mode == "radiance"));
        CHECK(num(c, "nan_pixels") == 0);
        CHECK(is_png(*(*c.find("images")->as_array())[0].find("path")->as_string()));
        const Json::Array& parts = *r.find("content")->as_array();
        const auto image = std::ranges::find_if(parts, [](const Json& p) { return p.find("type") && *p.find("type")->as_string() == "image"; });
        REQUIRE(image != parts.end());
        CHECK(image->find("data")->as_string()->starts_with("iVBORw0KGgo"));  // the start of any PNG in base64
        bool gi = false;
        for (const auto& [name, ms] : *c.find("gpu")->find("passes_ms")->as_object()) gi |= name.starts_with("gi.");
        CHECK(gi == (mode == "radiance"));
    }
}

TEST_CASE("reflections can be turned off, and every capture tells whether it has them") {
    Session s;
    const auto capture = [&](std::string_view settings) { return s.tool("aether_capture", std::format(R"({{"camera":"/cam","width":64,"height":64,"frames":1,"settings":{}}})", settings)); };
    struct Case { const char* asked; bool reflections, fewer_rays; };
    for (const Case& c : {Case{R"({"mode":"radiance"})", true, false}, Case{R"({"mode":"radiance","fewer_rays":true})", true, true},
                          Case{R"({"mode":"radiance","reflections":false})", false, false}, Case{R"({"mode":"fast"})", false, false}}) {
        CAPTURE(c.asked);
        const Json r = capture(c.asked);
        const Json& used = *content(r).find("settings");
        CHECK(used.find("reflections")->as_bool() == c.reflections);
        CHECK(used.find("fewer_rays")->as_bool() == c.fewer_rays);
        bool traced = false;
        for (const auto& [name, ms] : *content(r).find("gpu")->find("passes_ms")->as_object()) traced |= name.starts_with("refl.");
        CHECK(traced == c.reflections);
        CHECK(content(r).find("indirect_light")->as_string()->contains("traced reflections") == c.reflections);
    }
    const auto lasting = [&](std::string_view args) { return *content(s.tool("aether_command", std::format(R"({{"command":"render.settings","args":{}}})", args))).find("reflections")->as_bool(); };
    CHECK(lasting("{}"));
    CHECK_FALSE(lasting(R"({"reflections":false})"));
    CHECK_FALSE(lasting("{}"));
    CHECK(lasting(R"({"reflections":true})"));
}

TEST_CASE("a capture shows the run while there is one, says so, and the scene itself on request") {
    Session s;
    const auto shown = [&](std::string_view more) {
        const Json r = s.tool("aether_capture", std::format(R"({{"camera":"/cam","width":64,"height":64,"frames":1{}}})", more));
        return std::string(*content(r).find("world")->as_string());
    };
    CHECK(shown("") == "authored");
    s.tool("aether_sim", R"({"action":"step"})");
    CHECK(shown("") == "running");
    CHECK(shown(R"(,"world":"authored")") == "authored");
    CHECK(shown(R"(,"world":"running")") == "running");
    s.tool("aether_sim", R"({"action":"reset"})");
    CHECK(shown("") == "authored");
    s.tool("aether_capture", R"({"world":"running"})", false);
}

TEST_CASE("render.settings switches the mode for what follows, and one capture can differ") {
    Session s;
    const auto mode_of = [&](std::string_view args) { return *content(s.tool("aether_capture", args)).find("mode")->as_string(); };
    constexpr std::string_view plain = R"({"camera":"/cam","width":64,"height":64,"frames":1})";
    CHECK(mode_of(plain) == "fast");
    s.tool("aether_command", R"({"command":"render.settings","args":{"mode":"radiance"}})");
    CHECK(mode_of(plain) == "radiance");
    CHECK(mode_of(R"({"camera":"/cam","width":64,"height":64,"frames":1,"settings":{"mode":"fast"}})") == "fast");
    CHECK(mode_of(plain) == "radiance");
    s.tool("aether_command", R"({"command":"render.settings","args":{"mode":"other"}})", false);
}

TEST_CASE("resolution_scale draws fewer pixels than are shown, and every answer states both sizes") {
    Session s;
    const auto sizes = [](const Json& c) { return write_json(*c.find("internal_size")) + write_json(*c.find("output_size")); };
    constexpr std::string_view plain = R"({"camera":"/cam","width":320,"height":180,"frames":2})";
    CHECK(sizes(content(s.tool("aether_capture", plain))) == "[320,180][320,180]");
    const Json set = s.tool("aether_command", R"({"command":"render.settings","args":{"resolution_scale":0.5}})");
    CHECK(num(content(set), "resolution_scale") == 0.5);
    const Json r = s.tool("aether_capture", R"({"camera":"/cam","width":320,"height":180,"frames":2,"buffers":["final","depth"]})");
    const Json& c = content(r);
    CHECK(sizes(c) == "[160,90][320,180]");
    CHECK(num(*c.find("settings"), "resolution_scale") == 0.5);
    CHECK(num((*c.find("images")->as_array())[0], "width") == 320);
    CHECK(num((*c.find("images")->as_array())[1], "width") == 160);
    CHECK(c.find("gpu")->find("passes_ms")->find("upscale") != nullptr);
    const bool videos = s.videos();
    if (!videos) skip("videos in two sizes");
    for (const std::string realtime : {"true", "false"}) {
        if (!videos) break;
        const Json v = s.tool("aether_command", R"({"command":"capture.video","args":{"camera":"/cam","width":320,"height":180,"seconds":0.2,"fps":10,"realtime":)" + realtime + "}}");
        CHECK(sizes(content(v)) == "[160,90][320,180]");
    }
    CHECK(sizes(content(s.tool("aether_capture", R"({"camera":"/cam","width":320,"height":180,"frames":1,"settings":{"resolution_scale":0.75}})"))) == "[240,135][320,180]");
    for (const char* bad : {"0.49", "1.01", "0", "-1", "\"half\""}) s.tool("aether_command", std::format(R"({{"command":"render.settings","args":{{"resolution_scale":{}}}}})", bad), false);
    CHECK(num(content(s.tool("aether_command", R"({"command":"render.settings"})")), "resolution_scale") == 0.5);
}

TEST_CASE("the engine answers others during a long capture, and the capture can be cancelled") {
    Session s;
    const int id = s.post("aether_capture", R"({"camera":"/cam","width":3840,"height":2160,"frames":1024})");
    std::this_thread::sleep_for(300ms);
    Rpc other(s.dir.path / "s");
    double slowest = 0;
    for (int i = 0; i < 20; ++i) {
        const auto start = std::chrono::steady_clock::now();
        CHECK(other("scene.query").find("result") != nullptr);
        slowest = std::max(slowest, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }
    MESSAGE("slowest answer during a capture: ", slowest, " ms");
    CHECK(slowest < 100);
    const auto cancelled = std::chrono::steady_clock::now();
    s.bridge.write_line(std::format(R"({{"jsonrpc":"2.0","method":"notifications/cancelled","params":{{"requestId":{}}}}})", id));
    // A cancelled request gets no answer over MCP, so the next one shows that the renderer is free again.
    s.tool("aether_capture", R"({"camera":"/cam","width":64,"height":64,"frames":1})");
    const double after = std::chrono::duration<double>(std::chrono::steady_clock::now() - cancelled).count();
    MESSAGE("next capture finished ", after, " s after cancelling");
    CHECK(after < 5);
    CHECK(std::ranges::count(s.answered, id) == 0);  // so it was still at work when cancelled
}

TEST_CASE("capture.video follows a path, in real time and as numbered images") {
    Session s;
    constexpr std::string_view path = R"("path":[{"time":0,"position":[-2,1,5],"look_at":[0,0.5,0]},{"time":0.4,"position":[2,1.5,5],"look_at":[0,0.5,0]}])";
    if (s.videos()) {
        const Json live = s.tool("aether_command", std::format(R"({{"command":"capture.video","args":{{"camera":"/cam","width":320,"height":180,{}}}}})", path));
        const Json& v = content(live);
        CHECK(v.find("realtime")->as_bool() == true);
        CHECK(num(v, "pictures") == 24);  // 0.4 s at 60 per second
        CHECK(std::filesystem::file_size(*v.find("path")->as_string()) > 1000);
        MESSAGE("measured: ", write_json(*v.find("measured")));
    } else skip("a video in real time");

    const Json still = s.tool("aether_command", std::format(R"({{"command":"capture.video","args":{{"camera":"/cam","width":320,"height":180,"fps":10,"realtime":false,"format":"png","frames":4,"settings":{{"mode":"radiance"}},{}}}}})", path));
    const Json& p = content(still);
    CHECK(p.find("realtime")->as_bool() == false);
    CHECK(*p.find("mode")->as_string() == "radiance");
    CHECK(num(p, "nan_pixels") == 0);
    std::size_t images = 0;
    for (const auto& f : std::filesystem::directory_iterator(*p.find("path")->as_string())) images += is_png(f.path());
    CHECK(images == 4);
}

TEST_CASE("malformed captures and videos are refused and harm nothing") {
    Session s;
    struct Case { std::string command, args; };
    const bool videos = s.videos();
    if (!videos) skip("malformed videos");
    std::vector<Case> cases;
    for (const std::string& name : std::vector<std::string>{"\"../../evil\"", "\"/tmp/evil\"", "\"a/b\"", "\"..\"", "\"a\\u0000b\"", "5"}) {
        cases.push_back({"capture", "\"name\":" + name});
        if (videos) cases.push_back({"capture.video", "\"name\":" + name});
    }
    cases.push_back({"capture", "\"name\":\"" + std::string(5000, 'x') + "\""});
    for (const char* args : {R"("width":0)", R"("width":100000,"height":100000)", R"("frames":0)", R"("frames":1000000000)",
                             R"("frames":1.5)", R"("exposure":1e39)", R"("exposure":"bright")", R"("camera":"/nobody")", R"("camera":"/ball")",
                             R"("camera":"/cam","view":{})", R"("view":{"fov_y":0})", R"("view":{"position":[0,0,0],"look_at":[0,0,0]})",
                             R"("view":{"position":[0,0,0],"direction":[0,0,0]})", R"("view":{"position":[1e30,0,0]})", R"("view":{"position":[0,0]})",
                             R"("view":{"look_at":[0,0,0]})", R"("view":{"frame":"/nobody"})", R"("buffers":["nope"])", R"("buffers":[])",
                             R"("settings":{"mode":"ultra"})", R"("settings":{"occlusion_radius":-1})", R"("inline_size":100000)", R"("unknown":1)"})
        cases.push_back({"capture", args});
    for (const char* args : {R"("seconds":1e9)", R"("seconds":-1)", R"("width":641)", R"("fps":0)", R"("path":[])", R"("orbit":{"degrees":1e30})", R"("orbit":{"center":[1e30,0,0]})",
                             R"("path":[{"time":1,"position":[0,0,0],"look_at":[0,0,-1]},{"time":0,"position":[1,0,0],"look_at":[0,0,-1]}])",
                             R"("path":[{"time":0,"position":[0,0,0]},{"time":1,"position":[1,0,0],"look_at":[0,0,-1]}])",
                             R"("path":[{"time":0,"position":[0,0,0],"look_at":[0,0,0]},{"time":1,"position":[1,0,0],"look_at":[0,0,-1]}])"})
        if (videos) cases.push_back({"capture.video", args});
    Rpc rpc(s.dir.path / "s");
    for (const Case& c : cases) {
        CAPTURE(c.command);
        CAPTURE(c.args.substr(0, 200));
        const Json r = rpc(c.command, "{" + c.args + "}");
        const Json* error = r.find("error");
        REQUIRE(error != nullptr);
        const std::string code = *error->find("code")->as_string();
        CHECK((code == "invalid_value" || code == "limit_exceeded" || code == "not_found" || code == "unknown_field"));
        CHECK(!error->find("message")->as_string()->empty());
    }
    CHECK(!std::filesystem::exists(s.dir.path / ".aether" / "captures" / "evil.png"));
    CHECK(num(content(s.tool("aether_capture", R"({"camera":"/cam","width":64,"height":64,"frames":1})")), "nan_pixels") == 0);  // still well

    // A folder that leads out of the project is not written to.
    const auto captures = s.dir.path / ".aether" / "captures", outside = s.dir.path.parent_path() / (s.dir.path.filename().string() + "_outside");
    std::filesystem::remove_all(captures);
    std::filesystem::create_directory(outside);
    std::filesystem::create_directory_symlink(outside, captures);
    s.tool("aether_capture", R"({"camera":"/cam","width":64,"height":64,"frames":1,"name":"through"})", false);
    CHECK(std::filesystem::is_empty(outside));
    std::filesystem::remove_all(outside);
}

TEST_CASE("a name near a built-in one is answered with that name") {
    Session s;
    Rpc rpc(s.dir.path / "s");
    const auto told = [&](std::string_view component, std::string_view field, std::string_view name) {
        REQUIRE_OK(rpc("scene.apply", std::format(R"({{"ops":[{{"op":"patch","entity":"/ball","patch":{{"{}":{{"{}":"{}"}}}}}}]}})", component, field, name)));
        const Json found = rpc("scene.validate");
        REQUIRE_OK(found);
        const Json& issues = *found.find("result")->find("issues");
        return issues.as_array()->empty() ? std::string() : str(issues, "0.code") + " " + str(issues, "0.message");
    };
    CHECK(told("Material", "base_color_texture", "asset:tiles").empty());
    const std::string near = told("Material", "base_color_texture", "asset:tile");
    MESSAGE(near);
    CHECK(near.starts_with("asset_missing asset:tile: "));
    CHECK(near.contains("did you mean asset:tiles?"));
    // A capture says it, too.
    CHECK(write_json(s.tool("aether_capture", R"({"camera":"/cam","width":160,"height":90,"frames":1})")).contains("did you mean asset:tiles?"));
    // Too far from all: no guess, but what there is.
    const std::string far = told("Material", "base_color_texture", "asset:marble");
    CHECK_FALSE(far.contains("did you mean"));
    CHECK(far.contains("asset:tiles"));
    CHECK(told("Material", "base_color_texture", "").empty());
    CHECK(told("MeshRenderer", "mesh", "Plane").contains("did you mean asset:plane?"));
}

TEST_CASE("saving and loading a scene keeps built-in textures, and names that nothing has") {
    Session s;
    Rpc rpc(s.dir.path / "s");
    REQUIRE_OK(rpc("scene.apply", R"({"ops":[{"op":"patch","entity":"/ground","patch":{"Material":{"base_color_texture":"asset:tiles"}}},
        {"op":"patch","entity":"/ball","patch":{"Material":{"base_color_texture":"asset:tile"}}}]})"));
    const auto text = [&](const char* name) {
        std::ifstream f(s.dir.path / name);
        return std::string(std::istreambuf_iterator<char>(f), {});
    };
    REQUIRE_OK(rpc("scene.save", R"({"path":"a.scene"})"));
    REQUIRE_OK(rpc("scene.new", R"({"discard":true})"));
    REQUIRE_OK(rpc("scene.load", R"({"path":"a.scene"})"));
    REQUIRE_OK(rpc("scene.save", R"({"path":"b.scene"})"));
    CHECK(text("a.scene").contains("\"asset:tiles\""));
    CHECK(text("a.scene").contains("\"asset:tile\""));
    CHECK(text("a.scene") == text("b.scene"));
    const Json found = rpc("scene.validate");
    CHECK(at(found, "result.issues").as_array()->size() == 1);
    CHECK(str(found, "result.issues.0.reference") == "asset:tile");
}
