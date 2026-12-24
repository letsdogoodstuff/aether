#include "aether/video/video_writer.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <string>
#include <vector>

#include "boxes.h"
#include "system.h"
#include "window/film.h"

using namespace aether;
using video::VideoWriter;

namespace {
namespace fs = std::filesystem;

std::string why(const Errors& e) { return std::string(to_string(e[0].code)) + ": " + e[0].message; }
template <class T>
void need(const Result<T>& r) {
    if (!r) FAIL(why(r.error()));
}
using Rgb = std::array<std::uint8_t, 3>;
struct Picture {
    std::uint32_t width, height, pitch;
    std::vector<std::byte> bytes;
    // Rows are longer than the picture, and what lies behind it is bright.
    Picture(std::uint32_t w, std::uint32_t h, Rgb color) : width(w), height(h), pitch(w * 4 + 64), bytes(std::size_t{pitch} * h, std::byte{255}) { fill(0, 0, w, h, color); }
    void fill(std::uint32_t left, std::uint32_t top, std::uint32_t w, std::uint32_t h, Rgb color) {
        for (std::uint32_t y = top; y < top + h; ++y)
            for (std::uint32_t x = left; x < left + w; ++x)
                for (std::size_t c = 0; c < 3; ++c) bytes[std::size_t{y} * pitch + std::size_t{x} * 4 + c] = std::byte{color[c]};
    }
};
void add(VideoWriter& v, const Picture& p, double seconds) { need(v.add(p.bytes, p.pitch, seconds)); }
double off(const test::Frame& f, Rgb want) {
    double worst = 0;
    for (std::size_t c = 0; c < 3; ++c) worst = std::max(worst, std::abs(static_cast<double>(f.center[c]) - want[c]));
    return worst;
}
}  // namespace

TEST_CASE("colours come back as they were, and the file says which they are" * doctest::skip(!test::kFilms)) {
    const test::TempDir folder;
    const fs::path file = folder.path / "colors.mp4";
    const std::vector<Rgb> colors{{0, 0, 0}, {255, 255, 255}, {128, 128, 128}, {255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {200, 100, 40}, {20, 60, 90}, {250, 240, 10}};
    for (const std::uint32_t height : {180u, 1080u}) {  // small videos and large ones are guessed to have different colours
        auto v = VideoWriter::create({.path = file, .width = 320, .height = height, .fps = 10});
        need(v);
        for (std::size_t i = 0; i < colors.size(); ++i) add(**v, Picture(320, height, colors[i]), static_cast<double>(i) / 10);
        need((*v)->finish(0.9));
        const auto frames = test::decode(file);
        REQUIRE(frames.size() == colors.size());
        for (std::size_t i = 0; i < colors.size(); ++i) {
            CAPTURE(i);
            CHECK(off(frames[i], colors[i]) < 4);
        }
        const test::Boxes boxes(file);
        const test::Track* track = boxes.of("vide");
        REQUIRE(track);
        const auto said = track->box ? track->box : track->stream;
        REQUIRE(said);
        CHECK(said->primaries == 1);
        CHECK(said->transfer == 13);  // sRGB
        CHECK(said->matrix == 1);
        CHECK_FALSE(said->full);
    }
}

TEST_CASE("a video has any even size" * doctest::skip(!test::kFilms)) {
    const test::TempDir folder;
    for (const auto& [w, h] : {std::array{64u, 64u}, {66u, 50u}, {130u, 98u}, {1366u, 768u}, {606u, 1082u}, {1918u, 1078u}, {3840u, 2160u}}) {
        CAPTURE(w);
        CAPTURE(h);
        const fs::path file = folder.path / "size.mp4";
        auto v = VideoWriter::create({.path = file, .width = w, .height = h, .fps = 30});
        need(v);
        // Bright in the very middle, where it is looked at, and dark around: so nothing is stretched, moved or cut.
        Picture p(w, h, {20, 20, 20});
        p.fill(w / 2 - 6, h / 2 - 6, 12, 12, {220, 220, 220});
        for (int i = 0; i < 3; ++i) add(**v, p, i / 30.0);
        need((*v)->finish(0.1));
        const auto frames = test::decode(file);
        REQUIRE(frames.size() == 3);
        for (const auto& f : frames) CHECK(off(f, {220, 220, 220}) < 12);
    }
}

TEST_CASE("each picture has its own time, and the last ends when it should" * doctest::skip(!test::kFilms)) {
    const test::TempDir folder;
    const fs::path file = folder.path / "times.mp4";
    const std::vector<double> times{0, 0.0101, 0.0333, 0.05, 0.1234567, 0.2, 0.75, 0.7501, 0.9};
    for (const double fps : {60.0, 59.94, 24.0, 7.0, 1.0, 240.0}) {
        CAPTURE(fps);
        const double step = 1 / (std::min(fps, 172.0) * 1000) + 1e-6;  // what the file can tell apart at least
        auto v = VideoWriter::create({.path = file, .width = 128, .height = 96, .fps = fps});
        need(v);
        // Each has its own brightness, so that none is taken for another.
        for (std::size_t i = 0; i < times.size(); ++i) {
            const auto grey = static_cast<std::uint8_t>(20 + 25 * i);
            add(**v, Picture(128, 96, {grey, grey, grey}), times[i]);
        }
        need((*v)->finish(1.25));
        const auto frames = test::decode(file);
        REQUIRE(frames.size() == times.size());
        for (std::size_t i = 0; i < times.size(); ++i) {
            CAPTURE(i);
            CHECK(std::abs(frames[i].time - times[i]) < step);
            CHECK(std::abs(static_cast<double>(frames[i].center[1]) - (20 + 25 * static_cast<double>(i))) < 6);
        }
        const test::Boxes boxes(file);
        const test::Track* track = boxes.of("vide");
        REQUIRE(track);
        REQUIRE(track->lengths.size() == times.size());
        CHECK(std::abs(track->shown - 1.25) < std::max(step, track->unit));
    }
}

TEST_CASE("pictures at the video's own rate all last equally long" * doctest::skip(!test::kFilms)) {
    const test::TempDir folder;
    const fs::path file = folder.path / "even.mp4";
    for (const double fps : {24.0, 60.0, 59.94, 120.0}) {
        CAPTURE(fps);
        auto v = VideoWriter::create({.path = file, .width = 64, .height = 64, .fps = fps});
        need(v);
        for (int i = 0; i < 100; ++i) add(**v, Picture(64, 64, {90, 90, 90}), i / fps);
        need((*v)->finish(100 / fps));
        const test::Boxes boxes(file);
        const test::Track* track = boxes.of("vide");
        REQUIRE(track);
        REQUIRE(track->lengths.size() == 100);
        const auto [least, most] = std::ranges::minmax(track->lengths);
#ifdef _WIN32
        CHECK(least == most);
#else
        CHECK(most - least <= 1);  // 59.94 is not a whole number of the units there
#endif
    }
}

TEST_CASE("times that stand still or go back are moved on" * doctest::skip(!test::kFilms)) {
    const test::TempDir folder;
    const fs::path file = folder.path / "back.mp4";
    auto v = VideoWriter::create({.path = file, .width = 64, .height = 64});
    need(v);
    for (const double t : {0.0, 0.1, 0.1, 0.05, 0.2}) add(**v, Picture(64, 64, {90, 90, 90}), t);
    need((*v)->finish(0.3));
    const auto frames = test::decode(file);
    REQUIRE(frames.size() == 5);
    for (std::size_t i = 1; i < frames.size(); ++i) CHECK(frames[i].time > frames[i - 1].time);
    CHECK(frames[4].time == doctest::Approx(0.2).epsilon(1e-3));
}

TEST_CASE("sound is in step with the pictures, also if it comes a second early or late" * doctest::skip(!test::kFilms)) {
    const test::TempDir folder;
    const fs::path file = folder.path / "sound.mp4";
    constexpr int kRate = 48'000, kFps = 30, kSeconds = 4;
    // At 2 s a flash, and a tone that lasts as long.
    std::vector<std::int16_t> sound(std::size_t{kRate} * kSeconds * 2);
    for (std::size_t i = std::size_t{kRate} * 2; i < std::size_t{kRate} * 2 + kRate / 10; ++i)
        sound[i * 2] = sound[i * 2 + 1] = static_cast<std::int16_t>(16'000 * std::sin(2 * std::numbers::pi * 1000 * static_cast<double>(i) / kRate));
    for (const int ahead : {-kFps, 0, kFps}) {  // by how many pictures the sound is
        CAPTURE(ahead);
        auto v = VideoWriter::create({.path = file, .width = 128, .height = 96, .fps = kFps, .realtime = true, .sound = true});
        need(v);
        const std::span<const std::int16_t> all(sound);
        constexpr std::size_t kPart = kRate / kFps * 2;
        std::size_t given = 0;
        const auto until = [&](int picture) {
            const std::size_t end = std::min(static_cast<std::size_t>(std::max(picture, 0)) * kPart, all.size());
            if (end > given) need((*v)->add_sound(all.subspan(given, end - given)));
            given = std::max(given, end);
        };
        for (int i = 0; i < kFps * kSeconds; ++i) {
            until(i + 1 + ahead);
            const bool flash = i >= 2 * kFps && i < 2 * kFps + kFps / 10;
            add(**v, Picture(128, 96, flash ? Rgb{255, 255, 255} : Rgb{0, 0, 0}), static_cast<double>(i) / kFps);
        }
        until(kFps * kSeconds);
        need((*v)->finish(kSeconds));
        const auto frames = test::decode(file);
        const auto heard = test::decode_sound(file);
        REQUIRE(frames.size() == static_cast<std::size_t>(kFps * kSeconds));
        const auto seen = std::ranges::find_if(frames, [](const test::Frame& f) { return f.center[1] > 128; });
        const auto begins = std::ranges::find_if(heard, [](float s) { return std::abs(s) > 0.2f; });
        REQUIRE(seen != frames.end());
        REQUIRE(begins != heard.end());
        CHECK(seen->time == doctest::Approx(2.0).epsilon(1e-4));
        CHECK(static_cast<double>(begins - heard.begin()) / kRate == doctest::Approx(2.0).epsilon(0.001));  // 2 ms: where the tone rises
        const float loudest = *std::ranges::max_element(heard);
        CHECK(loudest > 0.44f);
        CHECK(loudest < 0.54f);
    }
}

TEST_CASE("sound may also come a second late where pictures are large and many" * doctest::skip(!test::kFilms)) {
    const test::TempDir folder;
    const fs::path file = folder.path / "late.mp4";
    constexpr int kFps = 60, kPictures = 90;
    auto v = VideoWriter::create({.path = file, .width = 1920, .height = 1080, .fps = kFps, .realtime = true, .sound = true});
    need(v);
    Picture p(1920, 1080, {0, 0, 0});
    const std::vector<std::int16_t> part(48'000 / kFps * 2, 100);
    std::uint32_t noise = 1;
    for (int i = 0; i < kPictures + kFps; ++i) {
        // No picture is like another, so that they need the bits they may have.
        for (std::size_t at = 0; at < p.bytes.size(); at += 31) p.bytes[at] = static_cast<std::byte>((noise = noise * 1'664'525 + 1'013'904'223) >> 24);
        if (i < kPictures) add(**v, p, static_cast<double>(i) / kFps);
        if (i >= kFps) need((*v)->add_sound(part));
    }
    need((*v)->finish(1.5));
    CHECK(test::decode(file).size() == kPictures);
    CHECK(std::abs(static_cast<double>(test::decode_sound(file).size()) / 48'000 - 1.5) < 0.05);
}

// Without sound for more than a second, one track may wait for the other for ever: see add_sound.
TEST_CASE("a video with a track of sound that stays empty is whole" * doctest::skip(!test::kFilms)) {
    const test::TempDir folder;
    const fs::path file = folder.path / "silent.mp4";
    auto v = VideoWriter::create({.path = file, .width = 64, .height = 64, .fps = 30, .sound = true});
    need(v);
    for (int i = 0; i < 27; ++i) add(**v, Picture(64, 64, {90, 90, 90}), i / 30.0);
    need((*v)->finish(0.9));
    CHECK(test::decode(file).size() == 27);
}

TEST_CASE("only finish() replaces a file" * doctest::skip(!test::kFilms)) {
    const test::TempDir folder;
    const fs::path file = folder.path / fs::path(u8"zwei B\u00e4ume \u6728.mp4");
    const auto entries = [&] { return std::distance(fs::directory_iterator(folder.path), fs::directory_iterator()); };
    std::ofstream(file) << "old";
    {
        auto v = VideoWriter::create({.path = file, .width = 64, .height = 64});
        need(v);
        for (int i = 0; i < 20; ++i) add(**v, Picture(64, 64, {90, 90, 90}), i / 60.0);
    }
    CHECK(fs::file_size(file) == 3);
    CHECK(entries() == 1);
    auto v = VideoWriter::create({.path = file, .width = 64, .height = 64});
    need(v);
    add(**v, Picture(64, 64, {90, 90, 90}), 0);
    need((*v)->finish(0.5));
    CHECK(test::decode(file).size() == 1);
    CHECK(entries() == 1);
}

TEST_CASE("what cannot be written is refused, with the reason" * doctest::skip(!test::kFilms)) {
    const test::TempDir folder;
    const fs::path file = folder.path / "refused.mp4";
    for (const auto& [w, h] : {std::array{0u, 64u}, {64u, 0u}, {63u, 64u}, {64u, 63u}}) {
        const auto v = VideoWriter::create({.path = file, .width = w, .height = h});
        REQUIRE_FALSE(v);
        CHECK(v.error()[0].code == ErrorCode::invalid_value);
    }
    CHECK_FALSE(VideoWriter::create({.path = folder.path / "missing" / "a.mp4", .width = 64, .height = 64}));
    auto v = VideoWriter::create({.path = file, .width = 64, .height = 64});
    need(v);
    const Picture p(64, 64, {90, 90, 90});
    CHECK_FALSE((*v)->add(std::span(p.bytes).first(1000), p.pitch, 0));
    CHECK_FALSE((*v)->add_sound(std::vector<std::int16_t>(960)));
    v->reset();
    CHECK(fs::is_empty(folder.path));
}
