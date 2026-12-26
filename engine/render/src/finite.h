#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace aether::render {

// Pixels of a copied float picture, four channels of halves or of floats, with a channel that is infinite or no number.
// `row` is the bytes of a row's pixels, `pitch` from one row to the next.
inline std::uint64_t count_not_finite(std::span<const std::byte> picture, std::size_t width, std::size_t height, std::size_t pitch, std::size_t row) {
    const std::size_t pixel = row / width;  // 8 or 16
    std::uint64_t out = 0;
    for (std::size_t y = 0; y < height; ++y) {
        const std::byte* at = picture.data() + y * pitch;
        for (std::size_t x = 0; x < width; ++x, at += pixel) {
            bool bad = false;
            if (pixel == 8) {
                std::array<std::uint16_t, 4> c{};
                std::memcpy(c.data(), at, sizeof c);
                for (const std::uint16_t v : c) bad |= (v & 0x7c00) == 0x7c00;
            } else {
                std::array<std::uint32_t, 4> c{};
                std::memcpy(c.data(), at, sizeof c);
                for (const std::uint32_t v : c) bad |= (v & 0x7f800000u) == 0x7f800000u;
            }
            out += bad;
        }
    }
    return out;
}

}  // namespace aether::render
