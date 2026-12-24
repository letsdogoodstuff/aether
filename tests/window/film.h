#pragma once

#include <array>
#include <filesystem>
#include <vector>

namespace test {

// Whether videos can be written and read here; see video_writer_none.cpp.
#if defined(__APPLE__) || defined(_WIN32)
inline constexpr bool kFilms = true;
#else
inline constexpr bool kFilms = false;
#endif

struct Frame {
    double time = 0;                  // seconds
    std::array<float, 3> center{};    // mean colour of the middle, 0 to 255
};
// Decodes a video with the system's own reader.
std::vector<Frame> decode(const std::filesystem::path& file);
// The left channel of its sound track at 48 kHz, -1 to 1; empty without one.
std::vector<float> decode_sound(const std::filesystem::path& file);

}  // namespace test
