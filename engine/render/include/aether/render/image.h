#pragma once

// Captured buffers as files and numbers. Development only: the Player does not link this.

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "aether/render/renderer.h"

namespace aether::render {

struct Statistics {
    std::uint64_t pixels = 0;
    std::uint64_t nan_count = 0, infinite_count = 0;  // pixels with such a value in any channel
    struct Channel { double min = 0, max = 0, mean = 0; };  // of the finite values
    std::vector<Channel> channels;
};
Statistics statistics(const Image& image);

// 8-bit RGBA to look at. `final` is returned as it is. Lighting is exposed by `ev100` and tone mapped like the final
// image; depth is scaled to the range present, and motion to the largest offset (red right, green down).
std::vector<std::uint8_t> to_display(const Image& image, float ev100, ToneCurve curve);

// Averages in linear light. Returns the image itself if it is not larger than `max_size` on either side.
struct Pixels {
    std::uint32_t width = 0, height = 0;
    std::vector<std::uint8_t> rgba;
};
Pixels downscale(Pixels image, std::uint32_t max_size);

std::string encode_png(std::uint32_t width, std::uint32_t height, std::span<const std::uint8_t> rgba);  // alpha is dropped
std::string encode_exr(const Image& image);  // 32-bit float, ZIP compressed; not for `final`

std::string base64(std::string_view bytes);

}  // namespace aether::render
