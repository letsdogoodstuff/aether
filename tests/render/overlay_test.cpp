// Text and boxes over the finished picture: where they are asked for, at the size of the output, and in no other buffer.
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <format>
#include <functional>

#include "aether/ui/ui.h"
#include "gpu.h"

using namespace test;

namespace {

std::shared_ptr<const ui::Picture> screen(std::string_view tree) {
    auto value = parse_json(tree);
    REQUIRE(value.has_value());
    auto node = ui::parse(*value);
    REQUIRE(node.has_value());
    auto out = std::make_shared<ui::Picture>();
    out->screens.push_back(std::make_shared<const ui::Node>(std::move(*node)));
    return out;
}

// In the middle a red box of 400 x 200 units, with a white word in it.
constexpr std::string_view kBox = R"({"kind":"box","style":{"justifyContent":"center","alignItems":"center"},"children":[
  {"kind":"box","style":{"width":400,"height":200,"backgroundColor":"#ff0000","justifyContent":"center","alignItems":"center"},
   "children":[{"kind":"text","text":"MMM","style":{"fontSize":80}}]}]})";

struct Rgb {
    int r, g, b;
    bool operator==(const Rgb&) const = default;
};
Rgb at(const render::Image& image, std::uint32_t x, std::uint32_t y) {
    const std::size_t i = (std::size_t{y} * image.width + x) * image.channels;
    const auto byte = [&](std::size_t k) { return static_cast<int>(image.bytes[i + k]); };
    return {byte(0), byte(1), byte(2)};
}

render::RenderResult shot(std::uint32_t width, std::uint32_t height, const std::shared_ptr<const ui::Overlay>& overlay, float scale = 1) {
    static Stage s;  // nothing: black
    return draw(s.extract(), look({0, 1, 5}, {0, 1, 0}), {Buffer::final, Buffer::hdr}, [&](auto& q) {
        q.width = width;
        q.height = height;
        q.frames = 2;
        q.ev100 = 10;
        q.settings.resolution_scale = scale;
        q.overlay = overlay;
    });
}

}  // namespace

TEST_CASE("boxes and text are drawn over final in pixels of the output, whatever the resolution scale") {
    ui::Painter painter;
    const auto picture = screen(kBox);
    for (const std::uint32_t height : {360u, 720u}) {
        const std::uint32_t width = height / 9 * 16;
        CAPTURE(height);
        const auto overlay = painter.paint(picture, width, height);
        REQUIRE(overlay);
        CHECK(painter.paint(picture, width, height) == overlay);  // unchanged: nothing is made again
        const float unit = static_cast<float>(height) / 1080;
        const auto left = static_cast<std::uint32_t>(std::lround(760 * unit)), right = static_cast<std::uint32_t>(std::lround(1160 * unit));
        const auto top = static_cast<std::uint32_t>(std::lround(440 * unit)), bottom = static_cast<std::uint32_t>(std::lround(640 * unit));
        for (const float scale : {1.0f, 0.5f}) {
            CAPTURE(scale);
            const auto drawn = shot(width, height, overlay, scale);
            const auto bare = shot(width, height, nullptr, scale);
            CHECK(drawn.warnings == bare.warnings);
            const render::Image& image = drawn.images[0];
            const Rgb red{255, 0, 0};
            // Outside the box the picture is what it was. It is not exactly black everywhere: the output is dithered.
            const auto untouched = [&](std::uint32_t x, std::uint32_t y) { return at(image, x, y) == at(bare.images[0], x, y); };
            // To the pixel: sharp edges at any scale.
            CHECK(at(image, left, top) == red);
            CHECK(at(image, right - 1, bottom - 1) == red);
            CHECK(untouched(left - 1, top));
            CHECK(untouched(right, bottom - 1));
            CHECK(untouched(left, top - 1));
            CHECK(untouched(left, bottom));
            std::size_t white = 0;
            for (std::uint32_t y = top; y < bottom; ++y)
                for (std::uint32_t x = left; x < right; ++x) white += at(image, x, y) == Rgb{255, 255, 255} ? 1 : 0;
            CHECK(white > static_cast<std::size_t>((right - left) * (bottom - top) / 50));
            // The light of the scene does not have it.
            CHECK(pixel(drawn.images[1], width / 2 - (right - left) / 2 + 2, top + 2).x == doctest::Approx(0));
        }
    }
}

TEST_CASE("alpha and opacity are blended on the displayed values, and a picture of another size is left out") {
    ui::Painter painter;
    const auto half = painter.paint(screen(R"({"kind":"box","style":{"backgroundColor":"#ffffff80"}})"), 64, 64);
    REQUIRE(half);
    const auto drawn = shot(64, 64, half);
    CHECK(std::abs(at(drawn.images[0], 32, 32).g - 128) <= 2);
    const auto other = shot(128, 64, half);
    CHECK(at(other.images[0], 32, 32).g < 8);
    CHECK(std::ranges::any_of(other.warnings, [](const std::string& w) { return w.find("another size") != std::string::npos; }));
    CHECK_FALSE(painter.paint(screen(R"({"kind":"box"})"), 64, 64));
}

TEST_CASE("pictures of a screen are drawn where their quads say, each with its own texels") {
    ui::Painter painter;
    auto picture = std::make_shared<ui::Picture>(*screen(R"({"kind":"box","style":{"alignItems":"flex-start"},"children":[
      {"kind":"image","src":"red.png","style":{"width":540,"height":1080}},{"kind":"image","src":"green.png","style":{"width":540,"height":1080}}]})"));
    for (const auto& [name, color] : {std::pair{"red.png", std::array<std::uint8_t, 4>{255, 0, 0, 255}}, std::pair{"green.png", std::array<std::uint8_t, 4>{0, 255, 0, 255}}}) {
        auto pixels = std::make_shared<ui::Pixels>(ui::Pixels{.width = 2, .height = 4, .rgba = {}});
        for (int i = 0; i < 8; ++i) pixels->rgba.insert(pixels->rgba.end(), color.begin(), color.end());
        picture->images[name] = pixels;
    }
    const auto overlay = painter.paint(picture, 64, 64);
    REQUIRE(overlay);
    CHECK(overlay->images.size() == 2);
    const auto drawn = shot(64, 64, overlay);
    CHECK(at(drawn.images[0], 16, 32) == Rgb{255, 0, 0});
    CHECK(at(drawn.images[0], 48, 32) == Rgb{0, 255, 0});
}

namespace {

// What a game shows while it is played: a score, a bar, two lines of hints, and the box of "You won".
std::string hud(int score) {
    return std::format(R"({{"kind":"box","style":{{"flexDirection":"column","alignItems":"flex-start","padding":32,"gap":12}},"children":[
      {{"kind":"text","text":"Score {} / 1000","style":{{"fontSize":40}}}},
      {{"kind":"box","style":{{"width":320,"height":24,"backgroundColor":"#00000099","borderRadius":4}},"children":[
        {{"kind":"box","style":{{"width":"75%","backgroundColor":"#d03030","borderRadius":4}}}}]}},
      {{"kind":"text","text":"Collect the three keys and open the gate at the end of the street.","style":{{"fontSize":28}}}},
      {{"kind":"text","text":"E: take   Space: jump   Esc: menu","style":{{"fontSize":24}}}},
      {{"kind":"box","style":{{"position":"absolute","left":0,"top":0,"width":"100%","height":"100%","justifyContent":"center","alignItems":"center"}},"children":[
        {{"kind":"box","style":{{"padding":48,"backgroundColor":"#000000cc","borderColor":"#ffffff","borderWidth":3,"borderRadius":16}},"children":[
          {{"kind":"text","text":"You won","style":{{"fontSize":96}}}}]}}]}}]}})", score);
}

double milliseconds(const std::function<void()>& work) {
    const auto began = std::chrono::steady_clock::now();
    work();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
}

}  // namespace

// The budget is 0.2 ms; the times are measured alone and reported. What is checked only catches a blunder while others work.
TEST_CASE("a game screen costs little to lay out and to draw") {
    ui::Painter painter;
    std::shared_ptr<const ui::Overlay> overlay;
    auto first = screen(hud(0));
    const double cold = milliseconds([&] { overlay = painter.paint(first, 1920, 1080); });
    REQUIRE(overlay);
    std::vector<double> changed, same;
    for (int i = 1; i <= 101; ++i) {
        const auto next = screen(hud(i * 7));
        changed.push_back(milliseconds([&] { overlay = painter.paint(next, 1920, 1080); }));
        same.push_back(milliseconds([&] { overlay = painter.paint(next, 1920, 1080); }));
    }
    std::ranges::sort(changed);
    std::ranges::sort(same);
    MESSAGE("paint at 1920x1080, ", overlay->quads.size(), " quads: first ", cold, " ms, changed median ", changed[50], " worst ", changed.back(), ", unchanged median ", same[50], " ms");
    CHECK(changed[50] < 5);
    Stage s;
    const auto r = draw(s.extract(), look({0, 1, 5}, {0, 1, 0}), {Buffer::final}, [&](auto& q) {
        q.width = 1920;
        q.height = 1080;
        q.frames = 64;
        q.ev100 = 10;
        q.overlay = overlay;
    });
    const auto pass = std::ranges::find(r.passes, "ui", &render::PassTime::name);
    REQUIRE(pass != r.passes.end());
    MESSAGE("ui pass at 1920x1080: median ", pass->ms, " ms of ", r.frames_measured, " frames");
    CHECK(pass->ms < 2);
}
