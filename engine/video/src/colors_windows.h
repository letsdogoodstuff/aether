#pragma once

// Colours, which Media Foundation leaves to us: turning pictures into what H.264 takes, and saying in the file what was done.

#include <cstddef>
#include <cstdint>
#include <filesystem>

#include "aether/core/error.h"

namespace aether::video {

// 8-bit sRGB to NV12: BT.709, 16 to 235, half as many colours in both directions, which lie at the left pixel of each pair and between
// its two rows, as readers assume where a file says nothing. `luma` has room for width * height bytes, `chroma` for half of that.
void to_nv12(const std::byte* rgba, std::size_t pitch, std::uint32_t width, std::uint32_t height, std::uint8_t* luma, std::uint8_t* chroma);

// Writes into a finished MP4 file that its pictures are like that. The encoder of Windows drops these facts, and players then guess, by
// size for example.
Result<void> say_colors(const std::filesystem::path& file);

}  // namespace aether::video
