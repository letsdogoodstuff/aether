// Pictures through the real `aether mcp` process and the engine it starts: what an AI client gets.
#include <algorithm>
#include <chrono>
#include <fstream>

#include "../nexus/process.h"

using namespace test;
using namespace std::chrono_literals;

namespace {

struct Session {
    TempDir dir;
    Process bridge{{AETHER_EXE, "mcp", "--socket", (dir.path / "s").string(), "--project", dir.path.string(), "--session", "eye"}};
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
            {"op":"create","path":"/cam","set":{"Camera":{"exposure_ev100":14},"Transform":{"position":[0,1,5]}}}]})");
    }
    ~Session() {
        if (auto client = Client::connect(dir.path / "s")) {
            Rpc rpc(dir.path / "s");
            if (const auto pid = static_cast<pid_t>(num(rpc("status"), "result.pid")); pid > 1) ::kill(pid, SIGKILL);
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
    const Json live = s.tool("aether_command", std::format(R"({{"command":"capture.video","args":{{"camera":"/cam","width":320,"height":180,{}}}}})", path));
    const Json& v = content(live);
    CHECK(v.find("realtime")->as_bool() == true);
    CHECK(num(v, "pictures") == 24);  // 0.4 s at 60 per second
    CHECK(std::filesystem::file_size(*v.find("path")->as_string()) > 1000);
    MESSAGE("measured: ", write_json(*v.find("measured")));

    const Json still = s.tool("aether_command", std::format(R"({{"command":"capture.video","args":{{"camera":"/cam","width":320,"height":180,"fps":10,"realtime":false,"format":"png","frames":4,"settings":{{"mode":"radiance"}},{}}}}})", path));
    const Json& p = content(still);
    CHECK(p.find("realtime")->as_bool() == false);
    CHECK(*p.find("mode")->as_string() == "radiance");
    CHECK(num(p, "nan_pixels") == 0);
    std::size_t images = 0;
    for (const auto& f : std::filesystem::directory_iterator(*p.find("path")->as_string())) images += is_png(f.path());
    CHECK(images == 4);
}
