#pragma once

// Clips that the tests make themselves.

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <string>
#include <vector>

namespace test {

inline void write_wav(const std::filesystem::path& path, const std::vector<std::int16_t>& samples, std::uint32_t channels = 1, std::uint32_t rate = 48000) {
    std::string out = "RIFF";
    const auto put = [&](std::uint32_t value, int bytes) {
        for (int i = 0; i < bytes; ++i) out += static_cast<char>((value >> (8 * i)) & 0xFF);
    };
    const auto size = static_cast<std::uint32_t>(samples.size() * 2);
    put(36 + size, 4);
    out += "WAVEfmt ";
    put(16, 4), put(1, 2), put(channels, 2), put(rate, 4), put(rate * channels * 2, 4), put(channels * 2, 2), put(16, 2);
    out += "data";
    put(size, 4);
    for (const std::int16_t s : samples) put(static_cast<std::uint16_t>(s), 2);
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << out;
}

inline std::int16_t sample(double value) { return static_cast<std::int16_t>(std::lround(value * 32767)); }

// `seconds` of a level that does not change, so that whatever jumps in the output is not the clip's.
inline std::vector<std::int16_t> level(double seconds, double value, std::uint32_t rate = 48000) {
    return std::vector<std::int16_t>(static_cast<std::size_t>(seconds * rate), sample(value));
}

inline std::vector<std::int16_t> sine(double seconds, double hertz, double amplitude, std::uint32_t rate = 48000) {
    std::vector<std::int16_t> out(static_cast<std::size_t>(seconds * rate));
    for (std::size_t i = 0; i < out.size(); ++i) out[i] = sample(amplitude * std::sin(2 * std::numbers::pi * hertz * static_cast<double>(i) / rate));
    return out;
}

// Noise that is the same every time; with `every`, in bursts of 40 ms, `every` seconds apart.
inline std::vector<std::int16_t> noise(double seconds, double amplitude, double every = 0, std::uint32_t rate = 48000) {
    std::vector<std::int16_t> out(static_cast<std::size_t>(seconds * rate));
    std::uint32_t state = 12345;
    for (std::size_t i = 0; i < out.size(); ++i) {
        state = state * 1664525u + 1013904223u;
        const bool quiet = every > 0 && std::fmod(static_cast<double>(i) / rate, every) > 0.04;
        out[i] = quiet ? std::int16_t{0} : sample(amplitude * (static_cast<double>(state >> 8) / 8388608.0 - 1));
    }
    return out;
}

}  // namespace test
