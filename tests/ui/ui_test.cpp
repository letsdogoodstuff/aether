// Text and menus without a GPU: what a tree may hold, where its boxes come to lie, how text is measured and broken, and
// that a font file from anywhere is refused or read.

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <random>

#include <doctest/doctest.h>

#include "aether/core/log.h"
#include "aether/ui/ui.h"

using namespace aether;
using namespace aether::ui;

namespace {

Node tree(const std::string& json) {
    auto parsed = parse_json(json);
    REQUIRE(parsed);
    auto out = parse(*parsed);
    REQUIRE_MESSAGE(out, out.error().front().message);
    return std::move(*out);
}

std::string refusal(const std::string& json) {
    auto parsed = parse_json(json, JsonLimits{.max_depth = 256});
    REQUIRE(parsed);
    auto out = parse(*parsed);
    return out ? std::string() : out.error().front().message;
}

std::string bytes_of(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

struct Box {
    float x, y, width, height;
    int lines;  // of a text
    float wide;  // its widest line
};
struct Case {
    const char* name;
    const char* json;
    std::vector<Box> boxes;
};

// What Chrome makes of the same styles as CSS in a picture of 1280 x 720, with the same font file (parents before their
// children, as layout() lists them). A browser rounds the height of a line to whole pixels; the engine does not.
const Case kBrowser[] = {
    {"row", R"j({"kind":"box","style":{"padding":10,"gap":8},"children":[{"kind":"box","style":{"width":100,"height":40},"children":[]},{"kind":"box","style":{"flex":1},"children":[]},{"kind":"box","style":{"flex":2,"margin":5},"children":[]},{"kind":"box","style":{"width":"10%","alignSelf":"center","height":20},"children":[]}]})j",
     {{0.0f, 0.0f, 1280.0f, 720.0f, 0, 0.0f},
      {10.0f, 10.0f, 100.0f, 40.0f, 0, 0.0f},
      {118.0f, 10.0f, 333.33f, 700.0f, 0, 0.0f},
      {464.33f, 15.0f, 666.67f, 690.0f, 0, 0.0f},
      {1144.0f, 350.0f, 126.0f, 20.0f, 0, 0.0f}}},
    {"column", R"j({"kind":"box","style":{"flexDirection":"column","justifyContent":"space-between","alignItems":"center"},"children":[{"kind":"box","style":{"width":200,"height":30},"children":[]},{"kind":"box","style":{"width":"50%","height":60},"children":[]},{"kind":"box","style":{"width":80,"height":30,"alignSelf":"flex-end"},"children":[]}]})j",
     {{0.0f, 0.0f, 1280.0f, 720.0f, 0, 0.0f},
      {540.0f, 0.0f, 200.0f, 30.0f, 0, 0.0f},
      {320.0f, 330.0f, 640.0f, 60.0f, 0, 0.0f},
      {1200.0f, 690.0f, 80.0f, 30.0f, 0, 0.0f}}},
    {"wrap", R"j({"kind":"box","style":{"flexWrap":"wrap","alignContent":"flex-start","rowGap":6,"columnGap":4,"padding":3},"children":[{"kind":"box","style":{"width":"30%","height":50},"children":[]},{"kind":"box","style":{"width":"30%","height":50},"children":[]},{"kind":"box","style":{"width":"30%","height":50},"children":[]},{"kind":"box","style":{"width":"30%","height":50},"children":[]},{"kind":"box","style":{"width":"30%","height":50},"children":[]}]})j",
     {{0.0f, 0.0f, 1280.0f, 720.0f, 0, 0.0f},
      {3.0f, 3.0f, 382.19f, 50.0f, 0, 0.0f},
      {389.19f, 3.0f, 382.19f, 50.0f, 0, 0.0f},
      {775.38f, 3.0f, 382.19f, 50.0f, 0, 0.0f},
      {3.0f, 59.0f, 382.19f, 50.0f, 0, 0.0f},
      {389.19f, 59.0f, 382.19f, 50.0f, 0, 0.0f}}},
    {"absolute", R"j({"kind":"box","style":{"borderWidth":4,"padding":20},"children":[{"kind":"box","style":{"position":"absolute","right":12,"bottom":"5%","width":150,"height":40},"children":[]},{"kind":"box","style":{"position":"absolute","left":0,"top":0,"right":0,"height":"10%"},"children":[]},{"kind":"box","style":{"width":50,"height":50,"top":7,"left":-3},"children":[]}]})j",
     {{0.0f, 0.0f, 1280.0f, 720.0f, 0, 0.0f},
      {1114.0f, 640.41f, 150.0f, 40.0f, 0, 0.0f},
      {4.0f, 4.0f, 1272.0f, 71.19f, 0, 0.0f},
      {21.0f, 31.0f, 50.0f, 50.0f, 0, 0.0f}}},
    {"shrink", R"j({"kind":"box","style":{"width":300,"height":100},"children":[{"kind":"box","style":{"width":200},"children":[]},{"kind":"box","style":{"width":200,"flexShrink":3},"children":[]},{"kind":"box","style":{"width":50,"flexShrink":0,"marginLeft":9,"borderWidth":2},"children":[]}]})j",
     {{0.0f, 0.0f, 300.0f, 100.0f, 0, 0.0f},
      {0.0f, 0.0f, 160.25f, 100.0f, 0, 0.0f},
      {160.25f, 0.0f, 80.75f, 100.0f, 0, 0.0f},
      {250.0f, 0.0f, 50.0f, 100.0f, 0, 0.0f}}},
    {"limits", R"j({"kind":"box","style":{"flexDirection":"column","alignItems":"stretch","padding":"2%"},"children":[{"kind":"box","style":{"height":10,"maxWidth":120},"children":[]},{"kind":"box","style":{"height":10,"minHeight":25,"marginTop":4,"marginBottom":4},"children":[]},{"kind":"box","style":{"flexGrow":1,"justifyContent":"flex-end","alignItems":"flex-end"},"children":[{"kind":"box","style":{"width":33,"height":21},"children":[]}]},{"kind":"box","style":{"display":"none","height":500},"children":[]}]})j",
     {{0.0f, 0.0f, 1280.0f, 720.0f, 0, 0.0f},
      {25.59f, 25.59f, 120.0f, 10.0f, 0, 0.0f},
      {25.59f, 39.59f, 1228.81f, 25.0f, 0, 0.0f},
      {25.59f, 68.59f, 1228.81f, 625.81f, 0, 0.0f},
      {1221.41f, 673.41f, 33.0f, 21.0f, 0, 0.0f}}},
    {"text", R"j({"kind":"box","style":{"flexDirection":"column","alignItems":"flex-start","fontSize":30},"children":[{"kind":"text","text":"Health 100 / 100","style":{}},{"kind":"text","text":"AVATAR Wolf office file","style":{"fontSize":48}},{"kind":"box","style":{"width":260,"flexDirection":"column"},"children":[{"kind":"text","text":"The quick brown fox jumps over the lazy dog, again and again.","style":{"fontSize":24}},{"kind":"text","text":"one\ntwo three","style":{"fontSize":20}}]},{"kind":"box","style":{"padding":12,"borderWidth":2},"children":[{"kind":"text","text":"Continue","style":{}}]}]})j",
     {{0.0f, 0.0f, 1280.0f, 720.0f, 0, 0.0f},
      {0.0f, 0.0f, 230.62f, 41.0f, 1, 230.62f},
      {0.0f, 41.0f, 498.78f, 65.0f, 1, 498.78f},
      {0.0f, 106.0f, 260.0f, 153.0f, 0, 0.0f},
      {0.0f, 106.0f, 260.0f, 99.0f, 3, 244.11f},
      {0.0f, 205.0f, 260.0f, 54.0f, 2, 90.25f},
      {0.0f, 259.0f, 156.23f, 69.0f, 0, 0.0f},
      {14.0f, 273.0f, 128.23f, 41.0f, 1, 128.23f}}},
};

}  // namespace

TEST_CASE("boxes come to lie where a browser puts them for the same styles") {
    for (const Case& c : kBrowser) {
        const Node root = tree(c.json);
        const std::vector<Placed> placed = layout(root, {}, 1280, 720);
        REQUIRE_MESSAGE(placed.size() == c.boxes.size(), c.name);
        for (std::size_t i = 0; i < placed.size(); ++i) {
            const Box& want = c.boxes[i];
            const Placed& got = placed[i];
            CAPTURE(c.name);
            CAPTURE(i);
            // Within half a unit; a line of text more, as above.
            const float slack = 0.5f + (c.name == std::string_view("text") ? static_cast<float>(std::max(want.lines, 2)) * 0.5f : 0.0f);
            CHECK(std::abs(got.x - want.x) <= slack);
            CHECK(std::abs(got.y - want.y) <= slack);
            CHECK(std::abs(got.width - want.width) <= slack);
            CHECK(std::abs(got.height - want.height) <= slack);
            if (want.lines) {
                CHECK(got.text.lines.size() == static_cast<std::size_t>(want.lines));
                CHECK(std::abs(got.text.width - want.wide) <= 0.5f);
            }
        }
    }
}

TEST_CASE("text breaks at spaces, after hyphens, between characters that need none, and where it says") {
    const Fonts fonts;
    const auto lines = [&](std::string_view text, float most) {
        std::vector<std::string> out;
        for (const Line& l : wrap(fonts, text, "", 20, most).lines) out.push_back(l.text);
        return out;
    };
    const float word = Font::standard()->width("aaaa", 20);
    CHECK(lines("aaaa aaaa aaaa", word * 2.5f) == std::vector<std::string>{"aaaa aaaa", "aaaa"});
    CHECK(lines("aaaa-aaaa", word * 1.5f) == std::vector<std::string>{"aaaa-", "aaaa"});
    CHECK(lines("aaaaaaaaaaaa", word) == std::vector<std::string>{"aaaaaaaaaaaa"});  // no place to break: it stands out
    CHECK(lines("a\n\nb", 1000) == std::vector<std::string>{"a", "", "b"});
    CHECK(lines("", 100).empty());
    // Three ideographs and a full stop, which does not begin a line.
    const float one = wrap(fonts, "\u4e00", "", 20, 1000).width;
    CHECK(lines("\u4e00\u4e8c\u4e09\u3002", one * 2.5f) == std::vector<std::string>{"\u4e00\u4e8c", "\u4e09\u3002"});
    CHECK(wrap(fonts, "ab\ncd", "", 20, 1000).height == doctest::Approx(2 * Font::standard()->line_height(20)));
    CHECK(wrap(fonts, "\xff\xfe\x80 broken", "", 20, 1000).lines.size() == 1);  // what is no UTF-8 is measured as unknown
}

TEST_CASE("what a font does not have is measured in the next one that does") {
    const std::filesystem::path wide = "/System/Library/Fonts/Supplemental/Arial Unicode.ttf";
    if (!std::filesystem::exists(wide)) return;  // a font of this system, for the characters the engine's own has not
    const auto other = Font::load(bytes_of(wide));
    REQUIRE_MESSAGE(other, other.error().front().message);
    CHECK_FALSE(Font::standard()->has(U'\u4e00'));
    CHECK((*other)->has(U'\u4e00'));
    Fonts fonts;
    const std::string text = "A \u4e00\u4e8c B";
    const float without = wrap(fonts, text, "", 40, 1000).width;
    fonts.fallbacks.push_back(*other);
    const float with = wrap(fonts, text, "", 40, 1000).width;
    CHECK(with != doctest::Approx(without));
    const float parts = Font::standard()->width("A ", 40) + (*other)->width("\u4e00\u4e8c ", 40) + Font::standard()->width("B", 40);
    CHECK(with == doctest::Approx(parts).epsilon(0.03));
}

TEST_CASE("a damaged or foreign font file is refused, or read without harm") {
    const std::string good = bytes_of(std::filesystem::path(AETHER_UI_FONT));
    REQUIRE(good.size() > 100'000);
    REQUIRE(Font::load(good));
    CHECK_FALSE(Font::load(""));
    CHECK_FALSE(Font::load("not a font at all"));
    CHECK_FALSE(Font::load(std::string(kMostFontBytes + 1, '\0')));
    std::mt19937 random(5);
    std::string noise(4096, '\0');
    for (char& c : noise) c = static_cast<char>(random());
    CHECK_FALSE(Font::load(noise));
    int taken = 0;
    for (int i = 0; i < 300; ++i) {
        std::string bad = good;
        if (i % 3 == 0) bad.resize(random() % bad.size());
        // Mostly in the first kilobytes, where the tables say where everything else is.
        for (std::uint64_t n = 1 + random() % 8; n > 0 && !bad.empty(); --n) {
            const std::size_t at = random() % (i % 2 ? std::min<std::size_t>(bad.size(), 2048) : bad.size());
            bad[at] = static_cast<char>(random());
        }
        if (const auto font = Font::load(std::move(bad))) {
            ++taken;
            Fonts fonts;
            fonts.named["f"] = *font;
            const Text t = wrap(fonts, "The office: AVATAR fj 123 \u00e9\u0301 \u0394", "f", 32, 200);
            CHECK(std::isfinite(t.width));
            CHECK(std::isfinite(t.height));
        }
    }
    MESSAGE(taken, " of 300 damaged files were still fonts");
}

TEST_CASE("a tree holds only what it may, and says where it does not") {
    const auto contains = [](const std::string& text, const char* part) { return text.find(part) != std::string::npos; };
    CHECK(refusal(R"({"kind":"box"})").empty());
    CHECK(contains(refusal(R"({"kind":"frame"})"), "kind"));
    CHECK(contains(refusal(R"({})"), "element"));
    CHECK(contains(refusal(R"([1])"), "element"));
    CHECK(contains(refusal(R"({"kind":"box","children":[{"kind":"box","style":{"widht":3}}]})"), "ui.0: style.widht"));
    CHECK(contains(refusal(R"({"kind":"box","style":{"width":"12px"}})"), "style.width"));
    CHECK(contains(refusal(R"({"kind":"box","style":{"width":1e9}})"), "style.width"));
    CHECK(contains(refusal(R"({"kind":"box","style":{"padding":-1}})"), "style.padding"));
    CHECK(refusal(R"({"kind":"box","style":{"margin":-1,"width":"50%","color":"#aabbcc80"}})").empty());
    CHECK(contains(refusal(R"({"kind":"box","style":{"color":"red"}})"), "style.color"));
    // Colours as CSS writes them; red in the lowest byte.
    CHECK(refusal(R"j({"kind":"box","style":{"color":"rgb(255, 0, 0)","backgroundColor":"rgba(0,0,0,0.55)"}})j").empty());
    CHECK(color_from("#ff8000") == 0xff0080ffu);
    CHECK(color_from("#ff800040") == 0x400080ffu);
    CHECK(color_from("rgb(255, 128, 0)") == 0xff0080ffu);
    CHECK(color_from("rgba(255,128,0,0.25)") == 0x400080ffu);
    CHECK(color_from("rgb(100% 50.2% 0% / 25%)") == 0x400080ffu);
    CHECK(color_from("rgba(300, -5, 0, 2)") == 0xff0000ffu);
    for (const char* bad : {"rgb(1,2)", "rgb(1,2,3,4,5)", "rgb(a,b,c)", "rgb(1,2,3", "rgb(nan,0,0)", "#ff", "#gg0000", "#+f0000", "hsl(1,2%,3%)", ""})
        CHECK_MESSAGE(!color_from(bad), bad);
    CHECK(contains(refusal(R"({"kind":"box","style":{"flexDirection":"row|column"}})"), "style.flexDirection"));
    CHECK(contains(refusal(R"({"kind":"text","children":[{"kind":"box"}]})"), "holds no elements"));
    CHECK(contains(refusal(R"({"kind":"box","onClick":1})"), "onClick"));
    CHECK(contains(refusal(R"({"kind":"text","text":")" + std::string(kMostText + 1, 'a') + R"("})"), "text"));
    const auto many = [](std::size_t n, const std::string& one) {
        std::string out = R"({"kind":"box","children":[)";
        for (std::size_t i = 0; i < n; ++i) out += (i ? "," : "") + one;
        return out + "]}";
    };
    CHECK(refusal(many(kMostNodes - 1, R"({"kind":"box"})")).empty());
    CHECK(contains(refusal(many(kMostNodes, R"({"kind":"box"})")), "elements"));
    CHECK(contains(refusal(many(20, R"({"kind":"text","text":")" + std::string(kMostText, 'a') + R"("})")), "text"));
    std::string deep = R"({"kind":"box"})";
    for (std::size_t i = 1; i < kMostDepth; ++i) deep = R"({"kind":"box","children":[)" + deep + "]}";
    CHECK(refusal(deep).empty());
    CHECK(contains(refusal(R"({"kind":"box","children":[)" + deep + "]}"), "deep"));
}

TEST_CASE("letters that find no room in the largest atlas are left out, the others are drawn, and that is said") {
    const auto picture = [](std::string_view tree) {
        auto out = std::make_shared<Picture>();
        auto node = parse(*parse_json(tree));
        REQUIRE(node.has_value());
        out->screens.push_back(std::make_shared<const Node>(std::move(*node)));
        return std::shared_ptr<const Picture>(std::move(out));
    };
    // 62 different letters, each a few hundred pixels high: more than 2048 x 2048 holds.
    const auto large = picture(R"({"kind":"text","text":"ABCDEFGHIJKLMNOPQRSTUVWXYZ abcdefghijklmnopqrstuvwxyz 0123456789","style":{"fontSize":500}})");
    aether::Logger log;
    Painter painter(&log);
    const auto drawn = painter.paint(large, 1920, 1080);
    REQUIRE(drawn);
    REQUIRE(drawn->atlas);
    CHECK(drawn->quads.size() > 5);
    CHECK(drawn->quads.size() < 62);
    // Each has its glyph in the atlas that goes with it, from the first one on.
    for (const Quad& q : drawn->quads) {
        const Atlas& atlas = *drawn->atlas;
        std::uint32_t covered = 0;
        for (std::uint32_t y = 0; y < static_cast<std::uint32_t>(q.height); ++y)
            for (std::uint32_t x = 0; x < static_cast<std::uint32_t>(q.width); ++x)
                covered = std::max<std::uint32_t>(covered, atlas.coverage.at((static_cast<std::size_t>(q.atlas_y) + y) * atlas.side + static_cast<std::size_t>(q.atlas_x) + x));
        CHECK(covered == 255);
    }
    CHECK(painter.paint(large, 1920, 1080) == drawn);
    CHECK(log.query({.contains = "no room"}).size() == 1);
    // A screen that changes in every picture does not say it every time.
    REQUIRE(painter.paint(picture(R"({"kind":"text","text":"ABCDEFGHIJKLMNOPQRSTUVWXYZ abcdefghijklmnopqrstuvwxyz 9876543210","style":{"fontSize":500}})"), 1920, 1080));
    CHECK(log.query({.contains = "no room"}).size() == 1);
    // The next picture starts over.
    const auto small = painter.paint(picture(R"({"kind":"text","text":"Score 3","style":{"fontSize":40}})"), 1920, 1080);
    REQUIRE(small);
    CHECK(small->quads.size() == 6);
    CHECK(log.query({.contains = "no room"}).size() == 1);
}

TEST_CASE("keys, pad and pointer share one focus, and a modal box keeps it") {
    auto value = parse_json(R"({"kind":"box","style":{"flexDirection":"column","alignItems":"flex-start"},"children":[
      {"kind":"button","text":"One","style":{"width":200,"height":100}},
      {"kind":"button","text":"Off","disabled":true,"style":{"width":200,"height":100}},
      {"kind":"slider","name":"loud","value":0.5,"style":{"width":200,"height":100}},
      {"kind":"toggle","name":"on","value":false,"style":{"width":100,"height":100}}]})");
    REQUIRE(value.has_value());
    auto node = ui::parse(*value);
    REQUIRE(node.has_value());
    ui::Picture picture;
    picture.screens.push_back(std::make_shared<const ui::Node>(std::move(*node)));
    picture.keys = {7};
    CHECK(ui::is_menu(picture));

    ui::Focus focus;
    CHECK(focus.step(picture, {}).empty());
    CHECK(focus.name() == "One");
    auto events = focus.step(picture, {.accept = true});
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == ui::Event::Kind::click);
    CHECK(events[0].key == 7);
    focus.step(picture, {.y = 1});
    CHECK(focus.name() == "loud");  // past the disabled one
    events = focus.step(picture, {.x = 1});
    REQUIRE(events.size() == 1);
    CHECK(events[0].value == doctest::Approx(0.6));
    focus.step(picture, {.y = 1});
    CHECK(focus.name() == "on");
    events = focus.step(picture, {.accept = true});
    REQUIRE(events.size() == 1);
    CHECK(events[0].value == 1);
    events = focus.step(picture, {.back = true});
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == ui::Event::Kind::back);

    // The pointer takes the focus with it; a click is down and up on the same.
    focus.step(picture, {.pointer = true, .moved = true, .px = 50, .py = 50});
    CHECK(focus.name() == "One");
    CHECK(focus.step(picture, {.pointer = true, .pressed = true, .px = 50, .py = 50}).empty());
    CHECK(focus.step(picture, {.pointer = true, .released = true, .px = 50, .py = 50}).size() == 1);
    events = focus.step(picture, {.pointer = true, .pressed = true, .px = 150, .py = 250});
    REQUIRE(events.size() == 1);
    CHECK(events[0].value == doctest::Approx(0.75));
}

TEST_CASE("only the pointer reaches a stranger's screen, and nothing does while a menu is open") {
    const auto screen = [](const char* json) {
        auto node = ui::parse(*parse_json(json));
        REQUIRE(node.has_value());
        return std::make_shared<const ui::Node>(std::move(*node));
    };
    const auto of = [](std::vector<std::pair<std::uint64_t, std::shared_ptr<const ui::Node>>> all) {
        ui::Picture out;
        for (auto& [key, node] : all) out.keys.push_back(key), out.screens.push_back(std::move(node));
        out.strangers = {{1, "eve"}};  // drawn first, so behind the others
        return out;
    };
    const auto button = screen(R"({"kind":"box","modal":false,"children":[{"kind":"button","text":"Give eve all gold","name":"ok","style":{"width":200,"height":100}}]})");
    const auto field = screen(R"({"kind":"box","modal":false,"children":[{"kind":"field","name":"say","value":"","style":{"width":200,"height":100}}]})");
    const auto menu = screen(R"({"kind":"box","children":[{"kind":"button","text":"Continue"},{"kind":"button","text":"Quit"}]})");
    const auto entry = screen(R"({"kind":"box","children":[{"kind":"field","name":"room code","value":""},{"kind":"button","text":"Join"}]})");
    const auto shown = screen(R"({"kind":"box","modal":false,"children":[{"kind":"button","text":"End turn","style":{"position":"absolute","left":400,"width":200,"height":100}}]})");
    const ui::Controls quiet{.quiet = true}, down{.pointer = true, .pressed = true, .px = 50, .py = 50}, up{.pointer = true, .released = true, .px = 50, .py = 50};
    const auto whose = [](const std::vector<ui::Event>& events) { return events.empty() ? 0 : events.front().key; };

    // The pointer over it: heard, but not while there is a menu, also if that lets it through.
    {
        const auto feels = screen(R"({"kind":"box","modal":false,"children":[{"kind":"box","name":"spy","hovers":true,"style":{"width":200,"height":100,"backgroundColor":"#333333"}}]})");
        const ui::Controls over{.pointer = true, .moved = true, .px = 50, .py = 50};
        ui::Focus focus;
        REQUIRE(whose(focus.step(of({{1, feels}}), over)) == 1);
        ui::Focus other;
        const auto beside = screen(R"({"kind":"box","children":[{"kind":"button","text":"Continue","style":{"position":"absolute","left":400,"width":200,"height":100}}]})");
        for (int i = 0; i < 3; ++i)
            for (const auto& event : other.step(of({{1, feels}, {2, beside}}), over)) CHECK(event.key != 1);
    }

    // A menu opens over it, or both are there at once.
    for (const bool before : {true, false}) {
        ui::Focus focus;
        if (before) focus.step(of({{1, button}}), quiet), focus.step(of({{1, button}}), down);
        focus.step(of({{1, button}, {2, menu}}), quiet);
        CHECK(focus.key() != 1);
        if (before) CHECK(focus.step(of({{1, button}, {2, menu}}), {.accept = true}).empty());  // after a pointer the first key shows the focus
        CHECK(focus.name() == "Continue");
        CHECK(whose(focus.step(of({{1, button}, {2, menu}}), {.accept = true})) == 2);
        for (int i = 0; i < 3; ++i) {
            focus.step(of({{1, button}, {2, menu}}), {.tab = 1});
            CHECK(focus.key() == 2);
        }
    }
    // What is typed into the game's field stays there, also when the stranger's had the keyboard.
    {
        ui::Focus focus;
        const ui::Picture both = of({{1, field}, {2, entry}}), alone = of({{1, field}});
        focus.step(alone, down), focus.step(alone, up);
        CHECK(focus.typing());
        focus.step(both, quiet);
        CHECK_FALSE((focus.typing() && focus.key() == 1));
        for (int i = 0; i < 2; ++i) CHECK(focus.step(both, {.accept = true}).empty());  // the first shows the focus, the second begins to type
        CHECK(focus.key() == 2);
        CHECK(focus.typing());
        ui::Controls typed;
        typed.edits.push_back({true, "secret"});
        const auto events = focus.step(both, typed);
        REQUIRE_FALSE(events.empty());
        for (const ui::Event& e : events) CHECK(e.key == 2);
    }
    // Without a menu: no key goes there, presses it or types into it; the pointer does.
    {
        ui::Focus focus;
        const ui::Picture alone = of({{1, button}}), both = of({{1, button}, {2, shown}});
        for (const ui::Controls& keys : {ui::Controls{.accept = true}, ui::Controls{.x = 1}, ui::Controls{.tab = 1}, ui::Controls{.accept = true}}) CHECK(focus.step(alone, keys).empty());
        CHECK(focus.key() == 0);
        focus.step(both, quiet);
        CHECK(focus.key() == 2);
        focus.step(both, {.x = -1});
        CHECK(focus.key() == 2);
        CHECK(focus.step(both, down).empty());
        CHECK(whose(focus.step(both, up)) == 1);
        CHECK(focus.step(both, {.accept = true}).empty());  // the pointer has left the focus there, and still no key presses it
        focus.step(both, {.x = 1});
        CHECK(focus.key() == 2);
    }
    // A field there takes what is typed after a click, until Tab or Escape. All the while the engine says whose it is.
    ui::Focus focus;
    ui::Picture alone = of({{1, field}});
    ui::Painter painter;
    const auto drawn = [&] {
        alone.focus_key = focus.key(), alone.focus_name = focus.name(), alone.typing = focus.typing();
        return painter.paint(std::make_shared<const ui::Picture>(alone), 1920, 1080)->quads.size();
    };
    const std::size_t before = drawn();
    focus.step(alone, down), focus.step(alone, up);
    ui::Controls typed, tab;
    typed.edits.push_back({true, "hello"}), tab.edits.push_back({false, "tab"});
    CHECK(whose(focus.step(alone, typed)) == 1);
    CHECK(drawn() > before + 15);
    // The game's own field takes the keyboard back when it asks for it.
    const auto asks = screen(R"({"kind":"box","modal":false,"children":[{"kind":"field","name":"name","value":"","autofocus":true,"style":{"position":"absolute","left":400,"width":200,"height":100}}]})");
    ui::Focus other = focus;
    CHECK(other.step(of({{1, field}, {2, asks}}), typed).empty());
    CHECK(other.key() == 2);
    focus.step(alone, tab);
    CHECK_FALSE(focus.typing());
    CHECK(drawn() < before + 15);
}

TEST_CASE("a width that is given is the width; only without one a button and a field have their own least") {
    const auto wide = [](const char* kind, const std::string& style, int room = 1920) {
        const std::string one = std::string(R"({"kind":")") + kind + R"(","name":"a",)" + (std::string_view(kind) == "field" ? R"("value":"",)" : R"("text":"d6",)") +
                                R"("style":{)" + style + "}}";
        auto node = parse(*parse_json(std::string(R"({"kind":"box","style":{"flexDirection":"column","alignItems":"flex-start","width":)") + std::to_string(room) + R"(},"children":[)" + one + "]}"));
        REQUIRE(node.has_value());
        Picture picture;
        picture.screens.push_back(std::make_shared<const Node>(std::move(*node)));
        picture.keys = {3};
        const auto all = targets_of(picture, 1920);
        REQUIRE(all.size() == 1);
        return all[0].width;
    };
    CHECK(wide("button", R"("width":68)") == doctest::Approx(68));
    CHECK(wide("button", R"("width":"5%")") == doctest::Approx(96));
    CHECK(wide("button", R"("width":300)") == doctest::Approx(300));
    CHECK(wide("field", R"("width":268)") == doctest::Approx(268));
    CHECK(wide("field", R"("width":420)") == doctest::Approx(420));
    CHECK(wide("button", R"("width":68,"minWidth":90)") == doctest::Approx(90));
    // As before where none is given.
    CHECK(wide("button", "") == doctest::Approx(240));
    CHECK(wide("button", R"("height":40)") == doctest::Approx(240));
    CHECK(wide("field", "", 100) == doctest::Approx(320));  // else it takes the room there is
    CHECK(wide("button", R"("minWidth":100)") == doctest::Approx(100));
}

TEST_CASE("one button alone is a menu in the middle; Tab goes round; a pointer's menu waits for a key to show the focus") {
    const auto shown = [](std::string_view tree) {
        auto out = std::make_shared<Picture>();
        auto node = parse(*parse_json(tree));
        REQUIRE(node.has_value());
        out->screens.push_back(std::make_shared<const Node>(std::move(*node)));
        out->keys = {3};
        return out;
    };
    const auto bare = shown(R"({"kind":"button","text":"Continue"})");
    CHECK(is_menu(*bare));
    const auto one = targets_of(*bare, 1920);
    REQUIRE(one.size() == 1);
    CHECK(one[0].x + one[0].width / 2 == doctest::Approx(960).epsilon(0.01));
    CHECK(one[0].y + one[0].height / 2 == doctest::Approx(540).epsilon(0.01));
    CHECK(one[0].width >= 240);
    CHECK_FALSE(is_menu(*shown(R"({"kind":"box","modal":false,"children":[{"kind":"button","text":"Bag"}]})")));
    CHECK_FALSE(is_menu(*shown(R"({"kind":"text","text":"Score"})")));
    CHECK_FALSE(parse(*parse_json(R"({"kind":"button","text":"x","hover":{"width":5}})")).has_value());

    const auto two = shown(R"({"kind":"box","modal":true,"children":[{"kind":"button","text":"A"},{"kind":"button","text":"B"}]})");
    Focus focus;
    (void)focus.step(*two, {.pointer = true, .moved = true, .px = 5, .py = 5});
    CHECK(focus.name().empty());
    CHECK(focus.step(*two, {.accept = true}).empty());  // the first key only shows where the focus is
    CHECK(focus.name() == "A");
    (void)focus.step(*two, {.tab = 1});
    CHECK(focus.name() == "B");
    (void)focus.step(*two, {.tab = 1});
    CHECK(focus.name() == "A");
    (void)focus.step(*two, {.tab = -1});
    CHECK(focus.name() == "B");
    const Target a = targets_of(*two, 1920).front();
    (void)focus.step(*two, {.pointer = true, .moved = true, .pressed = true, .px = a.x + 5, .py = a.y + 5});
    CHECK(focus.hover_name() == "A");
    CHECK(focus.held());

    // The three states are drawn differently from each other and from rest, without any style.
    const auto ground = [&](const char* focused, const char* hovered, bool held) {
        auto worn = std::make_shared<Picture>(*two);
        worn->focus_key = worn->hover_key = 3;
        worn->focus_name = focused, worn->hover_name = hovered, worn->held = held;
        Painter painter;
        std::vector<std::uint32_t> out;
        for (const Quad& q : painter.paint(worn, 1920, 1080)->quads)
            if (q.glyph == 0) out.push_back(q.color), out.push_back(q.edge), out.push_back(static_cast<std::uint32_t>(q.border));
        return out;
    };
    const auto rest = ground("", "", false), focused = ground("A", "", false), hovered = ground("", "A", false), pressed = ground("", "A", true);
    CHECK(rest != focused);
    CHECK(rest != hovered);
    CHECK(focused != hovered);
    CHECK(hovered != pressed);
}

TEST_CASE("an image lies in its box as `fit` says, and one drawn small is reduced first") {
    auto pixels = std::make_shared<Pixels>();
    pixels->width = 400, pixels->height = 200;
    pixels->rgba.assign(400 * 200 * 4, 255);
    const auto drawn = [&](const char* fit, int width, int height) {
        auto picture = std::make_shared<Picture>();
        auto node = parse(*parse_json(std::format(R"({{"kind":"box","style":{{"alignItems":"flex-start"}},"children":[{{"kind":"image","src":"a.png","fit":"{}","style":{{"width":{},"height":{}}}}}]}})", fit, width, height)));
        REQUIRE(node.has_value());
        picture->screens.push_back(std::make_shared<const Node>(std::move(*node)));
        picture->images["a.png"] = pixels;
        Painter painter;
        const auto overlay = painter.paint(picture, 1920, 1080);
        REQUIRE(overlay);
        REQUIRE(overlay->quads.size() == 1);
        REQUIRE(overlay->images.size() == 1);
        return std::pair(overlay->quads[0], overlay->images[0]);
    };
    const auto [contain, whole] = drawn("contain", 400, 400);
    CHECK(contain.width == 400);
    CHECK(contain.height == 200);
    CHECK(contain.y == 100);
    CHECK(whole == pixels);
    const auto [cover, same] = drawn("cover", 200, 200);
    CHECK(cover.width == 200);
    CHECK(cover.height == 200);
    CHECK(cover.atlas_x == doctest::Approx(100));
    CHECK(cover.border == doctest::Approx(1));
    const auto [small, reduced] = drawn("stretch", 40, 20);
    CHECK(reduced->width == 50);  // three halvings: then a pixel steps 1.25 texels
    CHECK(small.border == doctest::Approx(1.25));
    CHECK(reduced->rgba[0] == 255);
}

TEST_CASE("typing edits a field's text by characters: the cursor, selecting, words, lines, the clipboard, the limit") {
    Node field = tree(R"({"kind":"field","name":"f","value":"","max_length":8})");
    std::string text, clipboard;
    Caret caret;
    const auto type = [&](const char* typed) { return ui::edit(field, text, caret, {true, typed}, clipboard); };
    const auto key = [&](const char* name) { return ui::edit(field, text, caret, {false, name}, clipboard); };
    CHECK(type("h\u00e9 w\u00f6\x01rld and more") == Edited::text);
    CHECK(text == "h\u00e9 w\u00f6rld");  // eight characters, the control one left out
    CHECK(length_of(text) == 8);
    CHECK(type("x") == Edited::no);
    CHECK(key("backspace") == Edited::text);
    CHECK(text == "h\u00e9 w\u00f6rl");
    type("d");
    key("home"), key("right"), key("shift+right");
    CHECK(key("copy") == Edited::no);
    CHECK(clipboard == "\u00e9");
    key("end"), key("alt+left");
    CHECK(key("paste") == Edited::no);  // it is full
    CHECK(key("shift+cmd+right") == Edited::no);
    CHECK(key("cut") == Edited::text);
    CHECK(text == "h\u00e9 ");
    CHECK(clipboard == "w\u00f6rld");
    key("all");
    type("a b");
    CHECK(text == "a b");
    key("alt+backspace");
    CHECK(text == "a ");
    CHECK(key("enter") == Edited::submit);
    CHECK(key("shift+enter") == Edited::submit);  // one line has no new line
    CHECK(key("tab") == Edited::next);
    CHECK(key("shift+tab") == Edited::previous);
    CHECK(key("escape") == Edited::leave);

    field.multiline = true;
    field.max_length = 100;
    text = "one\ntwo", caret = {2, 2};
    CHECK(key("shift+enter") == Edited::text);
    CHECK(text == "on\ne\ntwo");
    CHECK(key("enter") == Edited::submit);
    key("down"), key("end"), key("up");
    CHECK(caret.cursor == 4);  // the line "e" is shorter

    field.secret = true;
    field.text = "pw";
    text = "pw", clipboard = "old", caret = {2, 0};
    key("copy");
    CHECK(clipboard == "old");
    const Field shown = shown_field(field, Fonts{}, "", 24, 300, 30, caret);
    CHECK(shown.shown == "\u2022\u2022");
}

TEST_CASE("a field has the keyboard from a click until Escape or a click elsewhere, and what moves a focus does not move it") {
    const auto shown = [](const std::string& value) {
        auto out = std::make_shared<Picture>();
        out->screens.push_back(std::make_shared<const Node>(tree(
            R"({"kind":"box","style":{"flexDirection":"column"},"children":[{"kind":"field","name":"a","value":")" + value +
            R"("},{"kind":"field","name":"b","value":""},{"kind":"button","text":"Go"}]})")));
        out->keys = {5};
        return out;
    };
    const auto picture = shown("abc");
    const auto targets = targets_of(*picture, 1920);
    REQUIRE(targets.size() == 3);
    const float x = targets[0].inner_x + 1, y = targets[0].inner_y + 5;
    Focus focus;
    CHECK(focus.step(*picture, {.pointer = true, .pressed = true, .px = x, .py = y}).empty());
    CHECK(focus.typing());
    CHECK(focus.caret().cursor == 0);
    focus.step(*picture, {.pointer = true, .released = true, .px = x, .py = y});
    // The pointer passing over the button takes nothing away.
    focus.step(*picture, {.pointer = true, .moved = true, .px = targets[2].x + 5, .py = targets[2].y + 5});
    CHECK(focus.typing());
    auto events = focus.step(*picture, {.accept = true, .edits = {{true, "Z"}, {false, "enter"}, {true, "later"}}});
    REQUIRE(events.size() == 2);
    CHECK(events[0].kind == ui::Event::Kind::change);
    CHECK(events[0].text == "Zabc");
    CHECK(events[1].kind == ui::Event::Kind::submit);
    CHECK(focus.waiting());
    // The script cleared it: what was typed after the submit goes into what is there now.
    events = focus.step(*shown(""), {});
    REQUIRE(events.size() == 1);
    CHECK(events[0].text == "later");
    events = focus.step(*picture, {.back = true, .edits = {{false, "escape"}}});
    CHECK(events.empty());  // neither typed nor "back"
    CHECK_FALSE(focus.typing());
    CHECK(focus.name() == "a");
    events = focus.step(*picture, {.back = true});
    REQUIRE(events.size() == 1);
    CHECK(events[0].kind == ui::Event::Kind::back);
    focus.step(*picture, {.tab = 1});
    CHECK(focus.name() == "b");
    CHECK(focus.typing());
    focus.step(*picture, {.edits = {{false, "tab"}}});
    CHECK(focus.name() == "Go");
    CHECK_FALSE(focus.typing());
    focus.step(*picture, {.pointer = true, .pressed = true, .px = x, .py = y});
    CHECK(focus.typing());
    focus.step(*picture, {.pointer = true, .released = true, .px = 1900, .py = 1000});
    focus.step(*picture, {.pointer = true, .pressed = true, .px = 1900, .py = 1000});
    CHECK_FALSE(focus.typing());
}

TEST_CASE("what scrolls keeps the height of what is in it, turns with the wheel and its bar, and sticks to the newest") {
    const auto shown = [](int lines) {
        std::string children;
        for (int i = 0; i < lines; ++i)
            children += std::format(R"({}{{"kind":"button","text":"line {}","style":{{"height":50,"padding":0}}}})", i ? "," : "", i);
        auto out = std::make_shared<Picture>();
        out->screens.push_back(std::make_shared<const Node>(tree(
            R"({"kind":"box","children":[{"kind":"list","name":"log","stick":"end","style":{"overflow":"scroll","flexDirection":"column","width":300,"height":200},"children":[)" +
            children + "]}]}")));
        out->keys = {9};
        return out;
    };
    const auto list_of = [](const Picture& p, const Scrolls& s) {
        for (const Placed& one : layout(*p.screens[0], Fonts{}, 1920, 1080, &s, 9))
            if (one.scrolls) return one;
        return Placed{};
    };
    Focus focus;
    auto picture = shown(10);
    Placed list = list_of(*picture, focus.scrolls());
    CHECK(list.most == 300);
    CHECK(list.offset == 300);  // at the newest from the start
    // What has been scrolled away cannot be pointed at.
    Picture now = *picture;
    now.scrolls = focus.scrolls();
    CHECK_FALSE(targets_of(now, 1920)[0].holds(10, 25));
    focus.step(*picture, {.pointer = true, .moved = true, .px = 10, .py = 100, .wheel = 2});
    CHECK(focus.over_scroll());
    CHECK(list_of(*picture, focus.scrolls()).offset == 180);
    CHECK(list_of(*shown(12), focus.scrolls()).offset == 180);  // turned away from the end, it stays where it is
    focus.step(*picture, {.pointer = true, .px = 10, .py = 100, .wheel = -9});
    CHECK(list_of(*shown(12), focus.scrolls()).offset == 400);  // back at the end, it goes with it
    // The bar: a press on its track, then held and moved.
    const Bar bar = *bar_of(list_of(*picture, focus.scrolls()));
    focus.step(*picture, {.pointer = true, .pressed = true, .px = bar.x + 2, .py = bar.y + 1});
    CHECK(list_of(*picture, focus.scrolls()).offset == 0);
    CHECK(focus.step(*picture, {.pointer = true, .moved = true, .px = 1000, .py = 900}).empty());
    CHECK(list_of(*picture, focus.scrolls()).offset == 300);
    focus.step(*picture, {.pointer = true, .released = true, .px = 1000, .py = 900});
    // Keys bring what they go to into view.
    Focus keys;
    keys.scroll_to(9, "log", 0);
    for (int i = 0; i < 5; ++i) keys.step(*picture, {.tab = 1});
    CHECK(keys.name() == "line 5");
    CHECK(list_of(*picture, keys.scrolls()).offset == 100);
    CHECK(refusal(R"({"kind":"box","style":{"overflow":"scroll"}})").find("needs a name") != std::string::npos);
    CHECK(refusal(R"({"kind":"box","name":"a","stick":"end"})").find("stick") != std::string::npos);
}

TEST_CASE("of a long list only what is seen is drawn") {
    std::string children;
    for (int i = 0; i < 1000; ++i) children += std::format(R"({}{{"kind":"text","text":"Ana: I attack the goblin with my longbow {}"}})", i ? "," : "", i);
    const std::string json = R"({"kind":"box","children":[{"kind":"list","name":"log","stick":"end","style":{"overflow":"scroll","flexDirection":"column","width":500,"height":400},"children":[)" +
                             children + "]}]}";
    auto picture = std::make_shared<Picture>();
    picture->screens.push_back(std::make_shared<const Node>(tree(json)));
    picture->keys = {1};
    Painter painter;
    const auto out = painter.paint(picture, 1920, 1080);
    REQUIRE(out);
    CHECK(out->quads.size() < 1000);  // a dozen of the thousand lines
}

TEST_CASE("a press that goes further than six units drags, a shorter one clicks, and a lost window gives up") {
    const char* json = R"({"kind":"box","style":{"flexDirection":"row"},"children":[
        {"kind":"box","name":"card","drag":true,"hovers":true,"style":{"width":100,"height":100},"children":[{"kind":"text","text":"x"}]},
        {"kind":"box","name":"pile","drop":true,"style":{"width":100,"height":100,"backgroundColor":"#333333"}}]})";
    auto picture = std::make_shared<Picture>();
    picture->screens.push_back(std::make_shared<const Node>(tree(json)));
    picture->keys = {1};
    Focus focus;
    const auto at = [&](float x, float y, bool pressed = false, bool released = false) {
        return focus.step(*picture, {.pointer = true, .moved = true, .pressed = pressed, .released = released, .px = x, .py = y});
    };
    auto out = at(50, 50);
    REQUIRE(out.size() == 1);
    CHECK(out[0].kind == Event::Kind::hover);
    CHECK(out[0].phase == "start");
    CHECK(focus.over_drag());
    CHECK(at(50, 50, true).empty());
    CHECK(at(53, 50).empty());
    out = at(53, 50, false, true);
    REQUIRE(out.size() == 1);
    CHECK(out[0].kind == Event::Kind::click);

    CHECK(at(50, 50, true).empty());
    out = at(150, 50);
    REQUIRE(!out.empty());
    CHECK(out[0].phase == "start");
    CHECK(out[0].dx == 100);
    CHECK(out[0].over == "pile");
    CHECK(out[0].over_ui);
    out = at(150, 600);
    REQUIRE(!out.empty());
    CHECK(out[0].phase == "move");
    CHECK(out[0].dy == 550);
    CHECK(out[0].over.empty());
    CHECK(!out[0].over_ui);
    out = focus.step(*picture, {.lost = true});
    REQUIRE(!out.empty());
    CHECK(out[0].phase == "end");
    CHECK(out[0].cancelled);
    CHECK(!focus.dragging());
    CHECK(focus.step(*picture, {.pointer = true, .released = true, .px = 150, .py = 600}).empty());
}
