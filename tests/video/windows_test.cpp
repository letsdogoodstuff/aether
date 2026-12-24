#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "aether/video/video_writer.h"
#include "colors_windows.h"
#include "media_foundation.h"
#include "system.h"
#include "window/film.h"

using namespace aether;

TEST_CASE("a Windows without Media Foundation is told apart from a mistake") {
    for (const auto& found : {video::load_media_foundation(L"aether_no_such_library.dll"), video::load_media_foundation(L"mfplat.dll", L"aether_no_such_library.dll")}) {
        REQUIRE_FALSE(found);
        CHECK(found.error()[0].code == ErrorCode::capability_missing);
        CHECK(found.error()[0].hint.find("Media Feature Pack") != std::string::npos);
    }
    CHECK(video::load_media_foundation());
}

TEST_CASE("a size that the encoder of Windows does not take is named") {
    const test::TempDir folder;
    const auto file = folder.path / "tiny.mp4";
    const auto v = video::VideoWriter::create({.path = file, .width = 2, .height = 2});
    REQUIRE_FALSE(v);
    CHECK(v.error()[0].code == ErrorCode::capability_missing);
    CHECK(v.error()[0].message.find("2x2") != std::string::npos);
    CHECK(v.error()[0].path == "width");
    CHECK(std::filesystem::is_empty(folder.path));
}

// Against the formulas of ITU-R BT.709 in double precision.
TEST_CASE("pictures become NV12 by BT.709, with the colours at the left pixel of a pair") {
    constexpr std::uint32_t w = 54, h = 38;
    std::vector<std::byte> rgba(std::size_t{w} * h * 4);
    std::mt19937 random(7);
    for (std::byte& b : rgba) b = static_cast<std::byte>(random() % 4 == 0 ? random() % 2 * 255 : random() % 256);
    std::vector<std::uint8_t> luma(std::size_t{w} * h), chroma(luma.size() / 2);
    video::to_nv12(rgba.data(), std::size_t{w} * 4, w, h, luma.data(), chroma.data());
    const auto at = [&](std::size_t x, std::size_t y, std::size_t c) { return static_cast<double>(rgba[(y * w + x) * 4 + c]); };
    const auto brightness = [](double r, double g, double b) { return 0.2126 * r + 0.7152 * g + 0.0722 * b; };
    double worst = 0;
    for (std::size_t y = 0; y < h; ++y)
        for (std::size_t x = 0; x < w; ++x) worst = std::max(worst, std::abs(luma[y * w + x] - (16 + brightness(at(x, y, 0), at(x, y, 1), at(x, y, 2)) * 219 / 255)));
    for (std::size_t y = 0; y < h; y += 2)
        for (std::size_t x = 0; x < w; x += 2) {
            double c[3];
            for (std::size_t i = 0; i < 3; ++i) c[i] = (at(x == 0 ? 0 : x - 1, y, i) + 2 * at(x, y, i) + at(x + 1, y, i) + at(x == 0 ? 0 : x - 1, y + 1, i) + 2 * at(x, y + 1, i) + at(x + 1, y + 1, i)) / 8;
            const double l = brightness(c[0], c[1], c[2]);
            worst = std::max(worst, std::abs(chroma[y / 2 * w + x] - std::min(128 + (c[2] - l) / 1.8556 * 224 / 255, 255.0)));
            worst = std::max(worst, std::abs(chroma[y / 2 * w + x + 1] - std::min(128 + (c[0] - l) / 1.5748 * 224 / 255, 255.0)));
        }
    CHECK(worst < 0.52);
    for (const int grey : {0, 1, 77, 128, 254, 255}) {
        std::ranges::fill(rgba, static_cast<std::byte>(grey));
        video::to_nv12(rgba.data(), std::size_t{w} * 4, w, h, luma.data(), chroma.data());
        CHECK(std::ranges::all_of(chroma, [](std::uint8_t c) { return c == 128; }));
        CHECK(luma[0] == std::lround(16 + grey * 219.0 / 255));
    }
}

TEST_CASE("a file that is not laid out as expected is refused and left alone") {
    const test::TempDir folder;
    const auto file = folder.path / "damaged.mp4";
    using namespace std::string_literals;
    for (const std::string& bytes : {""s, "\0\0\0\7moov"s, "\0\0\0\10moov"s, "\0\0\0\10moov\0\0\0\10free"s, "\0\0\0\20moov\0\0\0\10trak"s, "\0\0\1\0moov"s, "\0\0\0\1mdat"s}) {
        std::ofstream(file, std::ios::binary) << bytes;
        CHECK_FALSE(video::say_colors(file));
        std::ifstream in(file, std::ios::binary);
        CHECK(std::string(std::istreambuf_iterator<char>(in), {}) == bytes);
    }
}

namespace {
constexpr std::uint32_t kSmall = 64;
// Three pictures, not yet finished.
std::unique_ptr<video::VideoWriter> begun(const std::filesystem::path& file) {
    auto v = video::VideoWriter::create({.path = file, .width = kSmall, .height = kSmall, .fps = 30});
    REQUIRE(v);
    const std::vector<std::byte> grey(std::size_t{kSmall} * kSmall * 4, std::byte{90});
    for (int i = 0; i < 3; ++i) REQUIRE((*v)->add(grey, kSmall * 4, i / 30.0));
    return std::move(*v);
}
std::string bytes_of(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}
}  // namespace

TEST_CASE("a video that cannot have its name yet is kept, and the error says where") {
    const test::TempDir folder;
    const auto file = folder.path / "watched.mp4", kept = folder.path / "watched.mp4.partial.mp4";
    folder.write("watched.mp4", "old");
    {
        auto v = begun(file);
        const test::Fixed held(file);  // as by a player
        const auto done = v->finish(0.1);
        REQUIRE_FALSE(done);
        CHECK(done.error()[0].code == ErrorCode::permission_denied);
        CHECK(done.error()[0].message.find("kept as watched.mp4.partial.mp4") != std::string::npos);
    }
    CHECK(bytes_of(file) == "old");
    CHECK(test::decode(kept).size() == 3);
    REQUIRE(begun(file)->finish(0.1));
    CHECK(test::decode(file).size() == 3);
    CHECK_FALSE(std::filesystem::exists(kept));
}

TEST_CASE("what holds the older video for an instant does not keep the new one from its name") {
    const test::TempDir folder;
    const auto file = folder.path / "scanned.mp4";
    folder.write("scanned.mp4", "old");
    auto v = begun(file);
    auto held = std::make_unique<test::Fixed>(file);
    std::thread later([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        held.reset();
    });
    const auto done = v->finish(0.1);
    later.join();
    CHECK(done);
    CHECK(test::decode(file).size() == 3);
}

TEST_CASE("an end before the last picture leaves it an instant") {
    const test::TempDir folder;
    REQUIRE(begun(folder.path / "early.mp4")->finish(0));
    CHECK(test::decode(folder.path / "early.mp4").size() == 3);
}

TEST_CASE("a finished video takes nothing more") {
    const test::TempDir folder;
    auto v = begun(folder.path / "over.mp4");
    REQUIRE(v->finish(0.1));
    CHECK_FALSE(v->add(std::vector<std::byte>(std::size_t{kSmall} * kSmall * 4), kSmall * 4, 0.2));
    CHECK_FALSE(v->add_sound(std::vector<std::int16_t>(960)));
    CHECK_FALSE(v->finish(0.3));
}

TEST_CASE("a file that says its colours already is not told again") {
    const test::TempDir folder;
    const auto file = folder.path / "said.mp4";
    REQUIRE(begun(file)->finish(0.1));
    const std::string before = bytes_of(file);
    REQUIRE(before.find("colrnclx") != std::string::npos);
    CHECK(video::say_colors(file));
    CHECK(bytes_of(file) == before);
}
